#include "application/DebugDtos.h"
#include "application/DebugFacade.h"
#include "application/DebugService.h"
#include "core/Settings.h"
#include "domain/DebugError.h"
#include "domain/RspCodec.h"
#include "infrastructure/GdbSession.h"
#include "module.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "presentation/DebugBridge.h"
#include "presentation/DebugPane.h"

#include <QtTest>

#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>
#include <QWidget>

#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>

using namespace egt;
using namespace egt::debug;

namespace egt::debug::test {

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

QByteArray appendU32(QByteArray &out, quint32 value)
{
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
    out.append(static_cast<char>((value >> 16) & 0xFF));
    out.append(static_cast<char>((value >> 24) & 0xFF));
    return out;
}

template <typename Fn>
bool throwsKind(Fn fn, DebugErrorKind kind)
{
    try {
        fn();
    } catch (const DebugError &error) {
        return error.kind() == kind;
    } catch (...) {
        return false;
    }
    return false;
}

/// Poll ``predicate``, pumping the Qt event loop; false after ``timeoutMs``.
bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (predicate()) {
            return true;
        }
        QThread::msleep(2);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return predicate();
}

} // namespace

/// A tiny loopback GDB Server over a synthetic Cortex-M image. This is the
/// only server the tests talk to: no probe, no hardware, no outside port.
/// Packet parsing here is independent of the production codec so an encoding
/// bug cannot cancel itself out.
class FakeGdbServer final : public QObject {
    Q_OBJECT
public:
    static constexpr quint64 Base = 0x20000000;
    static constexpr int Size = 0x1000;

    explicit FakeGdbServer(QObject *parent = nullptr) : QObject(parent), m_server(new QTcpServer(this))
    {
        m_image = QByteArray(Size, '\0');
        for (int i = 0; i < Size; ++i) {
            m_image[i] = static_cast<char>(i & 0xFF);
        }
        resetRegisters();
        connect(m_server, &QTcpServer::newConnection, this, &FakeGdbServer::onNewConnection);
    }

    ~FakeGdbServer() override { stop(); }

    bool start() { return m_server->listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server->serverPort(); }
    quint64 base() const { return Base; }

    void stop()
    {
        if (m_socket) {
            m_socket->disconnect(this);
            m_socket->abort();
            m_socket->deleteLater();
            m_socket.clear();
        }
        m_server->close();
    }

    QVector<QString> requests() const { return m_requests; }
    QVector<QString> monitorCommands() const { return m_monitorCommands; }
    int interrupts() const { return m_interrupts; }
    bool halted() const { return m_halted; }
    QVector<quint32> registers() const { return m_registers; }
    quint32 pc() const { return m_registers.at(15); }
    QByteArray memory(quint64 address, int length) const
    {
        if (address < Base) {
            return {};
        }
        const quint64 offset = address - Base;
        if (offset >= static_cast<quint64>(m_image.size())) {
            return {};
        }
        return m_image.mid(static_cast<int>(offset), length);
    }

    void setMemory(quint64 address, const QByteArray &data)
    {
        if (address < Base) {
            return;
        }
        const int offset = static_cast<int>(address - Base);
        if (offset + data.size() > m_image.size()) {
            return;
        }
        m_image.replace(offset, data.size(), data);
    }

    void setRegister(int index, quint32 value)
    {
        if (index >= 0 && index < m_registers.size()) {
            m_registers[index] = value;
        }
    }

    bool hasRequestPrefix(const QString &prefix) const
    {
        for (const QString &request : m_requests) {
            if (request.startsWith(prefix)) {
                return true;
            }
        }
        return false;
    }

private slots:
    void onNewConnection()
    {
        while (m_server->hasPendingConnections()) {
            QTcpSocket *connection = m_server->nextPendingConnection();
            if (!m_socket.isNull()) {
                m_socket->disconnect(this);
                m_socket->abort();
                m_socket->deleteLater();
            }
            m_socket = connection;
            m_buffer.clear();
            connect(connection, &QTcpSocket::readyRead, this, &FakeGdbServer::onReadyRead);
            connect(connection, &QTcpSocket::disconnected, connection, &QObject::deleteLater);
        }
    }

    void onReadyRead()
    {
        if (m_socket.isNull()) {
            return;
        }
        m_buffer.append(m_socket->readAll());
        for (;;) {
            if (m_buffer.isEmpty()) {
                break;
            }
            const char first = m_buffer.at(0);
            if (first == '+' || first == '-') {
                m_buffer.remove(0, 1);
                continue;
            }
            if (static_cast<unsigned char>(first) == 0x03) {
                m_buffer.remove(0, 1);
                ++m_interrupts;
                m_halted = true;
                sendPacket(QByteArray("T02thread:1;"));
                continue;
            }
            const int start = m_buffer.indexOf('$');
            if (start < 0) {
                m_buffer.clear();
                break;
            }
            if (start > 0) {
                m_buffer.remove(0, start);
            }
            const int end = m_buffer.indexOf('#', 1);
            if (end < 0 || m_buffer.size() < end + 3) {
                break;
            }
            const QByteArray raw = m_buffer.mid(1, end - 1);
            bool ok = false;
            const int expected = m_buffer.mid(end + 1, 2).toInt(&ok, 16);
            m_buffer.remove(0, end + 3);
            quint32 sum = 0;
            for (char byte : raw) {
                sum += static_cast<unsigned char>(byte);
            }
            if (!ok || static_cast<int>(sum & 0xFF) != expected) {
                m_socket->write("-");
                continue;
            }
            m_socket->write("+");
            m_socket->flush();
            m_requests.append(QString::fromLatin1(raw));
            const QByteArray reply = answer(raw);
            if (!reply.isNull()) {
                sendPacket(reply);
            }
        }
    }

private:
    void resetRegisters()
    {
        m_registers.clear();
        for (int index = 0; index < 16; ++index) {
            if (index < 13) {
                m_registers.append(0x11111111u * static_cast<quint32>(index + 1));
            } else if (index == 13) {
                m_registers.append(0x20001000u);
            } else if (index == 14) {
                m_registers.append(0x1001u);
            } else {
                m_registers.append(0x1000u);
            }
        }
        m_registers.append(0x01000000u); // xpsr
        m_halted = true;
    }

    void sendPacket(const QByteArray &payload)
    {
        if (m_socket.isNull()) {
            return;
        }
        m_socket->write(framePacket(payload));
        m_socket->flush();
    }

    QByteArray answer(const QByteArray &payload)
    {
        if (payload.startsWith("qSupported")) {
            return QByteArray("PacketSize=4000;vContSupported+");
        }
        if (payload == "?") {
            return QByteArray("T05thread:1;");
        }
        if (payload == "g") {
            QByteArray raw;
            for (quint32 value : m_registers) {
                appendU32(raw, value);
            }
            return raw.toHex();
        }
        if (payload.startsWith('m')) {
            const int comma = payload.indexOf(',');
            if (comma < 0) {
                return QByteArray("E14");
            }
            bool okAddress = false;
            bool okLength = false;
            const quint64 address = payload.mid(1, comma - 1).toULongLong(&okAddress, 16);
            const int length = payload.mid(comma + 1).toInt(&okLength, 16);
            if (!okAddress || !okLength || address < Base
                || address - Base + static_cast<quint64>(length)
                    > static_cast<quint64>(m_image.size())) {
                return QByteArray("E14");
            }
            return memory(address, length).toHex();
        }
        if (payload.startsWith('M')) {
            const int colon = payload.indexOf(':');
            const int comma = payload.indexOf(',');
            if (colon < 0 || comma < 0 || comma > colon) {
                return QByteArray("E01");
            }
            bool okAddress = false;
            bool okLength = false;
            const quint64 address = payload.mid(1, comma - 1).toULongLong(&okAddress, 16);
            const int length = payload.mid(comma + 1, colon - comma - 1).toInt(&okLength, 16);
            const QByteArray data = QByteArray::fromHex(payload.mid(colon + 1));
            if (!okAddress || !okLength || data.size() != length || address < Base
                || address - Base + static_cast<quint64>(length)
                    > static_cast<quint64>(m_image.size())) {
                return QByteArray("E01");
            }
            setMemory(address, data);
            return QByteArray("OK");
        }
        if (payload.startsWith("Z1") || payload.startsWith("Z0")
            || payload.startsWith("z1") || payload.startsWith("z0")) {
            return QByteArray("OK");
        }
        if (payload == "vCont;c" || payload == "c") {
            m_halted = false;
            return QByteArray("OK");
        }
        if (payload == "vCont;s" || payload == "s") {
            m_halted = true;
            m_registers[15] += 2;
            return QByteArray("T05thread:1;");
        }
        if (payload == "vCont;t") {
            m_halted = true;
            return QByteArray("T02thread:1;");
        }
        if (payload == "vCont?") {
            return QByteArray("vCont;c;C;s;S");
        }
        if (payload == "R00") {
            resetRegisters();
            m_halted = true;
            return QByteArray("OK");
        }
        if (payload.startsWith("qRcmd,")) {
            const QByteArray command = QByteArray::fromHex(payload.mid(6));
            m_monitorCommands.append(QString::fromUtf8(command));
            const QByteArray text = QByteArray("monitor: ") + command + QByteArray("\n");
            sendPacket(QByteArray("O") + text.toHex());
            return QByteArray("OK");
        }
        if (payload == "D") {
            return QByteArray("OK");
        }
        return QByteArray();
    }

    QTcpServer *m_server = nullptr;
    QPointer<QTcpSocket> m_socket;
    QByteArray m_buffer;
    QByteArray m_image;
    QVector<quint32> m_registers;
    QVector<QString> m_requests;
    QVector<QString> m_monitorCommands;
    bool m_halted = true;
    int m_interrupts = 0;
};

/// Observer that records every published snapshot and log line.
class RecordingListener final : public DebugListener {
public:
    void onSnapshot(const DebugSnapshot &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshots.append(snapshot);
    }

    void onLog(const DebugLogEvent &event) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_logs.append(event);
    }

    QStringList logMessages() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        QStringList messages;
        for (const DebugLogEvent &event : m_logs) {
            messages.append(event.message);
        }
        return messages;
    }

    QVector<DebugSnapshot> snapshots() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshots;
    }

private:
    mutable std::mutex m_mutex;
    QVector<DebugSnapshot> m_snapshots;
    QVector<DebugLogEvent> m_logs;
};

// ---------------------------------------------------------------------------
// Domain: RSP codec, stop replies, registers, memory, commands
// ---------------------------------------------------------------------------

class TestDomain : public QObject {
    Q_OBJECT
private slots:
    void checksumAndFrameRoundtrip();
    void escaping();
    void rejectsBadFrames();
    void stopReplies();
    void registerParsing();
    void memoryCodec();
    void inputParsing();
    void commandBuilders();
};

void TestDomain::checksumAndFrameRoundtrip()
{
    QCOMPARE(checksum("abc"), quint8(0x26));
    QCOMPARE(checksum(QByteArray()), quint8(0));
    QCOMPARE(encodePacket("m0,1"), QByteArray("$m0,1#fa"));

    const QByteArray packet = encodePacket("m0,10");
    const DecodedPacket decoded = decodePacket(packet);
    QCOMPARE(decoded.payload, QByteArray("m0,10"));
    QCOMPARE(decoded.consumed, packet.size());

    const DecodedPacket trailing = decodePacket(packet + QByteArray("garbage"));
    QCOMPARE(trailing.payload, QByteArray("m0,10"));
    QCOMPARE(trailing.consumed, packet.size());
}

void TestDomain::escaping()
{
    const QByteArray raw("}#$*", 4);
    const QByteArray escaped = escapePayload(raw);
    QCOMPARE(escaped.size(), 8);
    QVERIFY(escaped.contains('}'));
    QCOMPARE(unescapePayload(escaped), raw);

    const QByteArray packet = encodePacket(raw);
    const DecodedPacket decoded = decodePacket(packet);
    QCOMPARE(decoded.payload, raw);
    QCOMPARE(decoded.consumed, packet.size());

    QVERIFY(throwsKind([] { unescapePayload(QByteArray(1, '}')); },
                       DebugErrorKind::Protocol));
}

void TestDomain::rejectsBadFrames()
{
    const QByteArray packet = encodePacket("OK");
    QByteArray broken = packet;
    broken[broken.size() - 1] = broken.at(broken.size() - 1) == '0' ? '1' : '0';
    QVERIFY(throwsKind([&] { decodePacket(broken); }, DebugErrorKind::Checksum));

    QVERIFY(throwsKind([] { decodePacket(QByteArray("OK#00")); },
                       DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { decodePacket(QByteArray("$OK")); },
                       DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { decodePacket(QByteArray("$OK#zz")); },
                       DebugErrorKind::Protocol));
}

void TestDomain::stopReplies()
{
    const StopReply trap = parseStopReply("T05thread:1;");
    QCOMPARE(trap.kind, StopKind::Stopped);
    QCOMPARE(trap.signal, 5);
    QCOMPARE(trap.threadId(), QStringLiteral("1"));
    QVERIFY(describeStopReply(trap).contains(QStringLiteral("SIGTRAP")));

    const StopReply segv = parseStopReply("S0b");
    QCOMPARE(segv.signal, 11);
    QCOMPARE(signalName(11), QStringLiteral("SIGSEGV"));

    QCOMPARE(parseStopReply("W00").kind, StopKind::Exited);
    QCOMPARE(parseStopReply("X0b").kind, StopKind::Terminated);
    QVERIFY(throwsKind([] { parseStopReply("E01"); }, DebugErrorKind::Remote));
    QVERIFY(throwsKind([] { parseStopReply(QByteArray()); }, DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { parseStopReply("T0"); }, DebugErrorKind::Protocol));

    QVERIFY(isStopReplyPayload("S05"));
    QVERIFY(isStopReplyPayload("T05thread:1;"));
    QVERIFY(isStopReplyPayload("W00"));
    QVERIFY(!isStopReplyPayload("OK"));
    QVERIFY(!isStopReplyPayload("E01"));
    QVERIFY(!isStopReplyPayload(QByteArray()));
}

void TestDomain::registerParsing()
{
    QVector<quint32> values;
    for (int index = 0; index < CortexMRegisterCount; ++index) {
        values.append(0x1000u + static_cast<quint32>(index));
    }
    values[13] = 0x20001000u;
    values[14] = 0x1001u;
    values[15] = 0x08001234u;
    values[16] = 0x01000000u;

    QByteArray raw;
    for (quint32 value : values) {
        appendU32(raw, value);
    }
    const RegisterSet set = parseRegisterReply(raw.toHex());
    QCOMPARE(set.registers.size(), CortexMRegisterCount);
    QVERIFY(set.complete());
    QCOMPARE(set.registers.at(0).name, QStringLiteral("r0"));
    QCOMPARE(set.registers.at(12).name, QStringLiteral("r12"));
    QCOMPARE(set.registers.at(13).name, QStringLiteral("sp"));
    QCOMPARE(set.registers.at(13).value, quint32(0x20001000));
    QCOMPARE(set.registers.at(14).name, QStringLiteral("lr"));
    QCOMPARE(set.registers.at(15).name, QStringLiteral("pc"));
    QCOMPARE(set.registers.at(15).value, quint32(0x08001234));
    QCOMPARE(set.registers.at(16).name, QStringLiteral("xpsr"));
    const std::optional<quint32> pc = set.value(QStringLiteral("pc"));
    QVERIFY(pc.has_value());
    QCOMPARE(*pc, quint32(0x08001234));
    QVERIFY(!set.value(QStringLiteral("fpscr")).has_value());

    QByteArray shortRaw;
    for (int index = 0; index < 4; ++index) {
        appendU32(shortRaw, values.at(index));
    }
    const RegisterSet shorter = parseRegisterReply(shortRaw.toHex());
    QCOMPARE(shorter.registers.size(), 4);
    QVERIFY(!shorter.complete());

    // A trailing partial word is ignored instead of rejecting the whole reply.
    const RegisterSet partial = parseRegisterReply((shortRaw.toHex() + QByteArray("12")));
    QCOMPARE(partial.registers.size(), 4);

    QVERIFY(throwsKind([] { parseRegisterReply(QByteArray()); },
                       DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { parseRegisterReply(QByteArray("1234")); },
                       DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { parseRegisterReply(QByteArray("zzzzzzzz")); },
                       DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { parseRegisterReply(QByteArray("E01")); },
                       DebugErrorKind::Remote));
}

void TestDomain::memoryCodec()
{
    QCOMPARE(readMemoryCommand(0x20000000, 16), QByteArray("m20000000,10"));
    QCOMPARE(writeMemoryCommand(0x20000000, QByteArray::fromHex("deadbeef")),
             QByteArray("M20000000,4:deadbeef"));

    bool sawInvalid = false;
    try {
        readMemoryCommand(0, -1);
    } catch (const std::invalid_argument &) {
        sawInvalid = true;
    }
    QVERIFY(sawInvalid);

    QCOMPARE(parseMemoryReply(QByteArray("deadbeef")), QByteArray::fromHex("deadbeef"));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray("E14")); },
                       DebugErrorKind::Remote));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray()); },
                       DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray("abc")); },
                       DebugErrorKind::Protocol));
    QVERIFY(throwsKind([] { parseMemoryReply(QByteArray("zz")); },
                       DebugErrorKind::Protocol));

    const QString dump = formatHexDump(
        0x20000000, QByteArray::fromHex("00112233445566778899aabbccddeeff"));
    QVERIFY(dump.contains(QStringLiteral("20000000")));
    QVERIFY(dump.contains(QStringLiteral("00 11 22 33")));
    QVERIFY(dump.contains(QStringLiteral("........")));
    QVERIFY(formatHexDump(0, QByteArray()).isEmpty());
}

void TestDomain::inputParsing()
{
    const std::optional<quint64> hex = parseAddressText(QStringLiteral("0x20000000"));
    QVERIFY(hex.has_value());
    QCOMPARE(*hex, quint64(0x20000000));
    const std::optional<quint64> decimal = parseAddressText(QStringLiteral("536870912"));
    QVERIFY(decimal.has_value());
    QCOMPARE(*decimal, quint64(0x20000000));
    QVERIFY(!parseAddressText(QString()).has_value());
    QVERIFY(!parseAddressText(QStringLiteral("zz")).has_value());
    QVERIFY(!parseAddressText(QStringLiteral("-1")).has_value());

    QString error;
    const std::optional<QByteArray> spaced =
        parseHexBytes(QStringLiteral("DE AD BE EF"), &error);
    QVERIFY(spaced.has_value());
    QCOMPARE(*spaced, QByteArray::fromHex("deadbeef"));
    const std::optional<QByteArray> prefixed =
        parseHexBytes(QStringLiteral("0xdeadbeef"), &error);
    QVERIFY(prefixed.has_value());
    QCOMPARE(*prefixed, QByteArray::fromHex("deadbeef"));
    const std::optional<QByteArray> empty = parseHexBytes(QString(), &error);
    QVERIFY(empty.has_value());
    QVERIFY(empty->isEmpty());
    QVERIFY(!parseHexBytes(QStringLiteral("ABC"), &error).has_value());
    QVERIFY(error.contains(QStringLiteral("偶数")));
    QVERIFY(!parseHexBytes(QStringLiteral("GG"), &error).has_value());
    QVERIFY(error.contains(QStringLiteral("十六进制")));
}

void TestDomain::commandBuilders()
{
    QCOMPARE(breakpointCommand(BreakpointType::Hardware, 0x20000000, 4, true),
             QByteArray("Z1,20000000,4"));
    QCOMPARE(breakpointCommand(BreakpointType::Software, 0x20000000, 4, true),
             QByteArray("Z0,20000000,4"));
    QCOMPARE(breakpointCommand(BreakpointType::Hardware, 0x20000000, 4, false),
             QByteArray("z1,20000000,4"));
    QCOMPARE(breakpointCommand(BreakpointType::Software, 0x20000000, 4, false),
             QByteArray("z0,20000000,4"));

    QCOMPARE(monitorCommand(QStringLiteral("reset halt")),
             QByteArray("qRcmd,") + QByteArray("reset halt").toHex());
    QCOMPARE(stopReasonCommand(), QByteArray("?"));
    QCOMPARE(readRegistersCommand(), QByteArray("g"));
    QCOMPARE(continueCommand(), QByteArray("vCont;c"));
    QCOMPARE(continueLegacyCommand(), QByteArray("c"));
    QCOMPARE(stepCommand(), QByteArray("vCont;s"));
    QCOMPARE(stepLegacyCommand(), QByteArray("s"));
    QCOMPARE(haltCommand(), QByteArray("vCont;t"));
    QCOMPARE(resetCommand(), QByteArray("R00"));
    QCOMPARE(detachCommand(), QByteArray("D"));

    const QMap<QString, QString> features =
        parseSupportedReply(QByteArray("PacketSize=4000;vContSupported+"));
    QCOMPARE(features.value(QStringLiteral("PacketSize")), QStringLiteral("4000"));
    QVERIFY(features.contains(QStringLiteral("vContSupported+")));
}

// ---------------------------------------------------------------------------
// Application: refusals, lifecycle, loopback integration
// ---------------------------------------------------------------------------

class TestService : public QObject {
    Q_OBJECT
private slots:
    void refusalsBeforeConnect();
    void shutdownIdempotent();
    void connectFailureSurfaces();
    void silentServerTimesOut();
    void disconnectIdempotent();
};

void TestService::refusalsBeforeConnect()
{
    DebugService service(std::make_unique<GdbDebugSessionFactory>(GdbSessionOptions{}));

    QCOMPARE(service.readMemory(0x20000000, 4).status,
             DebugRequestResult::Status::NotConnected);
    QCOMPARE(service.readRegisters().status, DebugRequestResult::Status::NotConnected);
    QCOMPARE(service.halt().status, DebugRequestResult::Status::NotConnected);
    QCOMPARE(service.resume().status, DebugRequestResult::Status::NotConnected);
    QCOMPARE(service.reset().status, DebugRequestResult::Status::NotConnected);
    QCOMPARE(service.monitor(QStringLiteral("help")).status,
             DebugRequestResult::Status::NotConnected);
    QCOMPARE(service.connect(QString(), 3333).status,
             DebugRequestResult::Status::InvalidArgument);
    QCOMPARE(service.connect(QStringLiteral("127.0.0.1"), 0).status,
             DebugRequestResult::Status::InvalidArgument);
    QCOMPARE(service.connect(QStringLiteral("127.0.0.1"), 65536).status,
             DebugRequestResult::Status::InvalidArgument);

    service.shutdown();
    service.shutdown();
    service.shutdown();
    QCOMPARE(service.snapshot().state, DebugState::Disconnected);
    QVERIFY(!service.snapshot().connected);
    QCOMPARE(service.connect(QStringLiteral("127.0.0.1"), 3333).status,
             DebugRequestResult::Status::Shutdown);
    QCOMPARE(service.disconnect().status, DebugRequestResult::Status::Shutdown);
}

void TestService::shutdownIdempotent()
{
    DebugService service(std::make_unique<GdbDebugSessionFactory>(GdbSessionOptions{}));
    service.shutdown();
    service.shutdown();
    QCOMPARE(service.snapshot().state, DebugState::Disconnected);
    QVERIFY(service.snapshot().registers.isEmpty());
    QVERIFY(service.snapshot().breakpoints.isEmpty());
}

void TestService::connectFailureSurfaces()
{
    quint16 port = 0;
    {
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        port = probe.serverPort();
    }
    GdbSessionOptions options;
    options.connectTimeoutMs = 500;
    options.requestTimeoutMs = 500;
    DebugService service(std::make_unique<GdbDebugSessionFactory>(options));
    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), port).ok());
    QVERIFY(waitUntil([&] { return service.snapshot().state == DebugState::Error; }));
    QVERIFY(service.snapshot().error.contains(QStringLiteral("连接 GDB Server")));
    QVERIFY(!service.snapshot().connected);
    service.shutdown();
}

void TestService::silentServerTimesOut()
{
    // Accepts the TCP connection but never answers an RSP packet: the
    // handshake must fail with a timeout instead of hanging the worker.
    QTcpServer silent;
    QVERIFY(silent.listen(QHostAddress::LocalHost, 0));

    GdbSessionOptions options;
    options.connectTimeoutMs = 500;
    options.requestTimeoutMs = 200;
    DebugService service(std::make_unique<GdbDebugSessionFactory>(options));
    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), silent.serverPort()).ok());
    QVERIFY(waitUntil([&] { return service.snapshot().state == DebugState::Error; }, 5000));
    QVERIFY(service.snapshot().error.contains(QStringLiteral("超时")));
    QVERIFY(!service.snapshot().connected);
    service.shutdown();
}

void TestService::disconnectIdempotent()
{
    DebugService service(std::make_unique<GdbDebugSessionFactory>(GdbSessionOptions{}));
    QVERIFY(service.disconnect().ok());
    QVERIFY(service.disconnect().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return !snapshot.connected && snapshot.state == DebugState::Disconnected;
    }));
    service.shutdown();
}

class TestIntegration : public QObject {
    Q_OBJECT
private slots:
    void fullSession();
    void socketLossSurfaces();
};

void TestIntegration::fullSession()
{
    FakeGdbServer server;
    QVERIFY(server.start());

    GdbSessionOptions options;
    options.connectTimeoutMs = 1000;
    options.requestTimeoutMs = 1000;
    options.continueAckMs = 300;
    options.interruptTimeoutMs = 1000;
    DebugService service(std::make_unique<GdbDebugSessionFactory>(options));
    RecordingListener listener;
    const DebugUnsubscribe unsubscribe = service.subscribe(&listener);

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), server.port()).ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.connected && snapshot.state == DebugState::Halted;
    }));
    const DebugSnapshot connected = service.snapshot();
    QCOMPARE(connected.host, QStringLiteral("127.0.0.1"));
    QCOMPARE(connected.port, static_cast<int>(server.port()));
    QVERIFY(connected.hasStop);
    QCOMPARE(connected.stop.signal, 5);
    QCOMPARE(connected.registers.size(), CortexMRegisterCount);
    QCOMPARE(connected.registers.at(15).value, quint32(0x1000));
    QVERIFY(server.hasRequestPrefix(QStringLiteral("qSupported")));
    QVERIFY(server.hasRequestPrefix(QStringLiteral("?")));
    QVERIFY(server.hasRequestPrefix(QStringLiteral("g")));
    QVERIFY(waitUntil([&] {
        return listener.logMessages().contains(
            QStringLiteral("已连接 GDB Server 127.0.0.1:%1").arg(server.port()));
    }));

    // Registers reflect a target change when explicitly re-read.
    server.setRegister(0, 0xDEADBEEFu);
    QVERIFY(service.readRegisters().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.registers.size() == CortexMRegisterCount
            && snapshot.registers.at(0).value == 0xDEADBEEFu;
    }));

    // Memory read + write read-back.
    const QByteArray block = QByteArray::fromHex("00112233445566778899aabbccddeeff");
    server.setMemory(server.base(), block);
    QVERIFY(service.readMemory(server.base(), 16).ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.memory.valid && snapshot.memory.address == server.base()
            && snapshot.memory.data == block;
    }));
    QVERIFY(service.writeMemory(server.base() + 0x20, QByteArray::fromHex("deadbeef")).ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.memory.valid && snapshot.memory.address == server.base() + 0x20
            && snapshot.memory.data == QByteArray::fromHex("deadbeef")
            && server.memory(server.base() + 0x20, 4) == QByteArray::fromHex("deadbeef");
    }));

    // An out-of-range read is a non-fatal remote error.
    QVERIFY(service.readMemory(0x90000000, 4).ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return !snapshot.memory.valid && !snapshot.memory.error.isEmpty()
            && snapshot.hasError;
    }));
    QVERIFY(service.snapshot().memory.error.contains(QStringLiteral("E14")));

    // Hardware and software breakpoints.
    QVERIFY(service.setBreakpoint(0x20000100, true).ok());
    QVERIFY(waitUntil([&] { return service.snapshot().breakpoints.size() == 1; }));
    QVERIFY(server.hasRequestPrefix(QStringLiteral("Z1,20000100,4")));
    const DebugBreakpoint hardware = service.snapshot().breakpoints.at(0);
    QCOMPARE(hardware.address, quint64(0x20000100));
    QVERIFY(hardware.hardware);

    QVERIFY(service.setBreakpoint(0x20000100, false).ok());
    QVERIFY(waitUntil([&] { return service.snapshot().breakpoints.size() == 2; }));
    QVERIFY(server.hasRequestPrefix(QStringLiteral("Z0,20000100,4")));

    QVERIFY(service.clearBreakpoint(0x20000100, true).ok());
    QVERIFY(waitUntil([&] { return service.snapshot().breakpoints.size() == 1; }));
    QVERIFY(server.hasRequestPrefix(QStringLiteral("z1,20000100,4")));

    QVERIFY(service.clearBreakpoint(0x20000100, false).ok());
    QVERIFY(waitUntil([&] { return service.snapshot().breakpoints.isEmpty(); }));
    QVERIFY(server.hasRequestPrefix(QStringLiteral("z0,20000100,4")));

    // Resume, refuse register/memory access while running, then interrupt.
    QVERIFY(service.resume().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.running && snapshot.state == DebugState::Running;
    }));
    QVERIFY(!server.halted());
    QVERIFY(server.hasRequestPrefix(QStringLiteral("vCont;c")));
    QCOMPARE(service.step().status, DebugRequestResult::Status::Running);
    QCOMPARE(service.readMemory(server.base(), 4).status,
             DebugRequestResult::Status::Running);
    QCOMPARE(service.readRegisters().status, DebugRequestResult::Status::Running);
    QCOMPARE(service.monitor(QStringLiteral("help")).status,
             DebugRequestResult::Status::Running);

    QVERIFY(service.halt().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return !snapshot.running && snapshot.state == DebugState::Halted
            && snapshot.hasStop && snapshot.stop.signal == 2;
    }));
    QVERIFY(server.halted());
    QCOMPARE(server.interrupts(), 1);

    // Single step advances pc and refreshes the register table.
    const quint32 before = server.pc();
    QVERIFY(service.step().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.hasStop && snapshot.stop.signal == 5
            && snapshot.registers.size() == CortexMRegisterCount
            && snapshot.registers.at(15).value == before + 2;
    }));
    QCOMPARE(server.pc(), before + 2);

    // Reset goes through R00 and restores the fake's pc.
    QVERIFY(service.reset().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return !snapshot.running && snapshot.registers.size() == CortexMRegisterCount
            && snapshot.registers.at(15).value == quint32(0x1000);
    }));

    // Monitor through qRcmd, with console output captured.
    QVERIFY(service.monitor(QStringLiteral("reset halt")).ok());
    QVERIFY(waitUntil([&] {
        return service.snapshot().lastMonitorOutput.contains(QStringLiteral("reset halt"));
    }));
    QVERIFY(server.monitorCommands().contains(QStringLiteral("reset halt")));
    QVERIFY(waitUntil([&] {
        return listener.logMessages().contains(QStringLiteral("monitor reset halt"));
    }));

    QVERIFY(service.disconnect().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return !snapshot.connected && snapshot.state == DebugState::Disconnected;
    }));
    service.shutdown();
    server.stop();
    unsubscribe();
}

void TestIntegration::socketLossSurfaces()
{
    FakeGdbServer server;
    QVERIFY(server.start());

    GdbSessionOptions options;
    options.connectTimeoutMs = 1000;
    options.requestTimeoutMs = 1000;
    options.continueAckMs = 300;
    options.interruptTimeoutMs = 1000;
    DebugService service(std::make_unique<GdbDebugSessionFactory>(options));
    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), server.port()).ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.connected && snapshot.state == DebugState::Halted;
    }));

    server.stop();
    QVERIFY(service.readRegisters().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.state == DebugState::Error && !snapshot.connected
            && !snapshot.error.isEmpty();
    }));
    QVERIFY(!service.snapshot().registersValid);
    service.shutdown();
}

// ---------------------------------------------------------------------------
// Bridge: bounded queue and overflow policy
// ---------------------------------------------------------------------------

class TestBridge : public QObject {
    Q_OBJECT
private slots:
    void logOverflowKeepsNewest();
    void snapshotSurvivesLogOverflow();
};

void TestBridge::logOverflowKeepsNewest()
{
    DebugBridge bridge(nullptr, 4, 60000);
    QStringList messages;
    connect(&bridge, &DebugBridge::logArrived, this,
            [&messages](const DebugLogEvent &event) { messages.append(event.message); });
    for (int index = 0; index < 10; ++index) {
        bridge.onLog(DebugLogEvent{0, QStringLiteral("info"), QString::number(index)});
    }
    QCOMPARE(bridge.pending(), 4);
    QCOMPARE(bridge.dropped(), 6);
    QMetaObject::invokeMethod(&bridge, "flush", Qt::DirectConnection);
    QCOMPARE(messages.size(), 4);
    QCOMPARE(messages.first(), QStringLiteral("6"));
    QCOMPARE(messages.last(), QStringLiteral("9"));
}

void TestBridge::snapshotSurvivesLogOverflow()
{
    DebugBridge bridge(nullptr, 2, 60000);
    int snapshots = 0;
    connect(&bridge, &DebugBridge::snapshotChanged, this,
            [&snapshots](const DebugSnapshot &) { ++snapshots; });
    DebugSnapshot snapshot;
    snapshot.revision = 1;
    bridge.onLog(DebugLogEvent{0, QStringLiteral("info"), QStringLiteral("first")});
    bridge.onSnapshot(snapshot);
    bridge.onLog(DebugLogEvent{0, QStringLiteral("info"), QStringLiteral("second")});
    QCOMPARE(bridge.pending(), 2);
    QCOMPARE(bridge.dropped(), 1);
    QMetaObject::invokeMethod(&bridge, "flush", Qt::DirectConnection);
    QCOMPARE(snapshots, 1);
}

// ---------------------------------------------------------------------------
// Presentation: offscreen pane with a fake facade
// ---------------------------------------------------------------------------

namespace {

/// In-memory DebugApi for the GUI tests: no threads, no sockets.
class FakeDebugApi final : public DebugApi {
public:
    FakeDebugApi()
    {
        state.host = QString::fromLatin1(DefaultHost);
        state.port = DefaultPort;
        state.registersValid = true;
        for (int index = 0; index < CortexMRegisterCount; ++index) {
            state.registers.append(
                RegisterValue{cortexMRegisterName(index), 0x1000u + static_cast<quint32>(index)});
        }
    }

    DebugSnapshot state;
    QStringList calls;
    QVector<QPair<quint64, int>> reads;
    QVector<QPair<quint64, QByteArray>> writes;
    QVector<QPair<quint64, bool>> setBreakpoints;
    QVector<QPair<quint64, bool>> clearBreakpoints;
    QStringList monitors;
    int shutdowns = 0;

    DebugRequestResult connect(const QString &host, int port) override
    {
        calls.append(QStringLiteral("connect"));
        const QString canonical = host.trimmed();
        if (canonical.isEmpty() || port < 1 || port > 65535) {
            return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                               QStringLiteral("地址或端口无效"));
        }
        state.host = canonical;
        state.port = port;
        state.connected = true;
        state.running = false;
        state.state = DebugState::Halted;
        state.hasStop = true;
        state.stop = StopReply{StopKind::Stopped,
                               5,
                               {{QStringLiteral("thread"), QStringLiteral("1")}},
                               QByteArray("T05thread:1;")};
        state.hasError = false;
        state.error.clear();
        return DebugRequestResult::success();
    }

    DebugRequestResult disconnect() override
    {
        calls.append(QStringLiteral("disconnect"));
        state.connected = false;
        state.running = false;
        state.state = DebugState::Disconnected;
        state.hasStop = false;
        return DebugRequestResult::success();
    }

    DebugRequestResult halt() override
    {
        calls.append(QStringLiteral("halt"));
        state.running = false;
        state.state = DebugState::Halted;
        return DebugRequestResult::success();
    }

    DebugRequestResult resume() override
    {
        calls.append(QStringLiteral("resume"));
        state.running = true;
        state.state = DebugState::Running;
        return DebugRequestResult::success();
    }

    DebugRequestResult step() override
    {
        calls.append(QStringLiteral("step"));
        state.running = false;
        state.state = DebugState::Halted;
        state.registers[15].value += 2;
        return DebugRequestResult::success();
    }

    DebugRequestResult reset() override
    {
        calls.append(QStringLiteral("reset"));
        state.running = false;
        state.state = DebugState::Halted;
        state.hasStop = false;
        return DebugRequestResult::success();
    }

    DebugRequestResult readRegisters() override
    {
        calls.append(QStringLiteral("readRegisters"));
        return DebugRequestResult::success();
    }

    DebugRequestResult readMemory(quint64 address, int length) override
    {
        calls.append(QStringLiteral("readMemory"));
        reads.append({address, length});
        QByteArray data;
        for (int index = 0; index < length; ++index) {
            data.append(static_cast<char>(index & 0xFF));
        }
        state.memory.valid = true;
        state.memory.address = address;
        state.memory.data = data;
        state.memory.error.clear();
        return DebugRequestResult::success();
    }

    DebugRequestResult writeMemory(quint64 address, const QByteArray &data) override
    {
        calls.append(QStringLiteral("writeMemory"));
        writes.append({address, data});
        state.memory.valid = true;
        state.memory.address = address;
        state.memory.data = data;
        state.memory.error.clear();
        return DebugRequestResult::success();
    }

    DebugRequestResult setBreakpoint(quint64 address, bool hardware, int size) override
    {
        calls.append(QStringLiteral("setBreakpoint"));
        setBreakpoints.append({address, hardware});
        state.breakpoints.append(DebugBreakpoint{address, hardware, size});
        return DebugRequestResult::success();
    }

    DebugRequestResult clearBreakpoint(quint64 address, bool hardware, int size) override
    {
        Q_UNUSED(size);
        calls.append(QStringLiteral("clearBreakpoint"));
        clearBreakpoints.append({address, hardware});
        for (int index = state.breakpoints.size() - 1; index >= 0; --index) {
            const DebugBreakpoint &breakpoint = state.breakpoints.at(index);
            if (breakpoint.address == address && breakpoint.hardware == hardware) {
                state.breakpoints.removeAt(index);
            }
        }
        return DebugRequestResult::success();
    }

    DebugRequestResult monitor(const QString &command) override
    {
        calls.append(QStringLiteral("monitor"));
        monitors.append(command);
        state.lastMonitorOutput = QStringLiteral("monitor: %1").arg(command);
        return DebugRequestResult::success();
    }

    DebugSnapshot snapshot() const override { return state; }

    DebugUnsubscribe subscribe(DebugListener *listener) override
    {
        Q_UNUSED(listener);
        return []() {};
    }

    void shutdown(int timeoutMs) override
    {
        Q_UNUSED(timeoutMs);
        ++shutdowns;
    }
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
        for (int index = 0; index < panes.size(); ++index) {
            if (panes.at(index).spec.id == id) {
                delete panes.at(index).widget;
                panes.removeAt(index);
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
    void paneConnectMemoryAndBreakpoints();
    void paneRunningAndErrors();
    void paneSettings();
    void moduleActivateDeactivate();
};

void TestGui::paneConnectMemoryAndBreakpoints()
{
    FakeDebugApi api;
    DebugPane pane(&api);

    auto *host = pane.findChild<QLineEdit *>(QStringLiteral("debug-host"));
    QVERIFY(host != nullptr);
    QCOMPARE(host->text(), QStringLiteral("127.0.0.1"));
    auto *port = pane.findChild<QSpinBox *>(QStringLiteral("debug-port"));
    QVERIFY(port != nullptr);
    QCOMPARE(port->value(), DefaultPort);

    auto *connectButton = pane.findChild<QPushButton *>(QStringLiteral("debug-connect"));
    auto *disconnectButton = pane.findChild<QPushButton *>(QStringLiteral("debug-disconnect"));
    QVERIFY(connectButton != nullptr);
    QVERIFY(connectButton->isEnabled());
    QVERIFY(!disconnectButton->isEnabled());
    QVERIFY(!pane.findChild<QPushButton *>(QStringLiteral("debug-resume"))->isEnabled());

    host->setText(QStringLiteral("192.168.0.10"));
    port->setValue(3334);
    connectButton->click();
    QVERIFY(api.calls.contains(QStringLiteral("connect")));
    QCOMPARE(api.state.host, QStringLiteral("192.168.0.10"));
    QCOMPARE(api.state.port, 3334);

    pane.applySnapshot(api.snapshot());
    QVERIFY(!connectButton->isEnabled());
    QVERIFY(disconnectButton->isEnabled());
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("debug-resume"))->isEnabled());
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("debug-step"))->isEnabled());
    QVERIFY(!pane.findChild<QPushButton *>(QStringLiteral("debug-halt"))->isEnabled());
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("debug-memory-read"))->isEnabled());

    auto *address = pane.findChild<QLineEdit *>(QStringLiteral("debug-memory-address"));
    auto *length = pane.findChild<QSpinBox *>(QStringLiteral("debug-memory-length"));
    address->setText(QStringLiteral("0x20000000"));
    length->setValue(8);
    pane.findChild<QPushButton *>(QStringLiteral("debug-memory-read"))->click();
    QCOMPARE(api.reads.size(), 1);
    QCOMPARE(api.reads.first().first, quint64(0x20000000));
    QCOMPARE(api.reads.first().second, 8);

    pane.applySnapshot(api.snapshot());
    auto *display = pane.findChild<QPlainTextEdit *>(QStringLiteral("debug-memory-display"));
    QVERIFY(display->toPlainText().contains(QStringLiteral("20000000")));
    QVERIFY(display->toPlainText().contains(QStringLiteral("00 01 02 03")));

    auto *writeEdit = pane.findChild<QLineEdit *>(QStringLiteral("debug-memory-write"));
    writeEdit->setText(QStringLiteral("DE AD BE EF"));
    pane.findChild<QPushButton *>(QStringLiteral("debug-memory-write-button"))->click();
    QCOMPARE(api.writes.size(), 1);
    QCOMPARE(api.writes.first().first, quint64(0x20000000));
    QCOMPARE(api.writes.first().second, QByteArray::fromHex("deadbeef"));

    auto *breakpointAddress =
        pane.findChild<QLineEdit *>(QStringLiteral("debug-breakpoint-address"));
    auto *breakpointType =
        pane.findChild<QComboBox *>(QStringLiteral("debug-breakpoint-type"));
    breakpointAddress->setText(QStringLiteral("0x20000100"));
    QCOMPARE(breakpointType->currentData().toBool(), true);
    pane.findChild<QPushButton *>(QStringLiteral("debug-breakpoint-add"))->click();
    QCOMPARE(api.setBreakpoints.size(), 1);
    QCOMPARE(api.setBreakpoints.first().first, quint64(0x20000100));
    QVERIFY(api.setBreakpoints.first().second);

    pane.applySnapshot(api.snapshot());
    auto *table = pane.findChild<QTableWidget *>(QStringLiteral("debug-breakpoint-table"));
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("0x20000100"));
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("硬件"));

    table->selectRow(0);
    pane.findChild<QPushButton *>(QStringLiteral("debug-breakpoint-remove"))->click();
    QCOMPARE(api.clearBreakpoints.size(), 1);
    QCOMPARE(api.clearBreakpoints.first().first, quint64(0x20000100));
    QVERIFY(api.clearBreakpoints.first().second);
    pane.applySnapshot(api.snapshot());
    QCOMPARE(table->rowCount(), 0);

    auto *monitorEdit = pane.findChild<QLineEdit *>(QStringLiteral("debug-monitor-command"));
    monitorEdit->setText(QStringLiteral("reset halt"));
    pane.findChild<QPushButton *>(QStringLiteral("debug-monitor-send"))->click();
    QCOMPARE(api.monitors.size(), 1);
    QCOMPARE(api.monitors.first(), QStringLiteral("reset halt"));

    // Bad input is refused in the pane and reported through the error label.
    auto *error = pane.findChild<QLabel *>(QStringLiteral("debug-error"));
    address->setText(QStringLiteral("zzz"));
    pane.findChild<QPushButton *>(QStringLiteral("debug-memory-read"))->click();
    QVERIFY(!error->isHidden());
    QVERIFY(error->text().contains(QStringLiteral("地址")));

    address->setText(QStringLiteral("0x20000000"));
    writeEdit->setText(QStringLiteral("ABC"));
    pane.findChild<QPushButton *>(QStringLiteral("debug-memory-write-button"))->click();
    QVERIFY(error->text().contains(QStringLiteral("偶数")));
}

void TestGui::paneRunningAndErrors()
{
    FakeDebugApi api;
    DebugPane pane(&api);
    QVERIFY(api.connect(QStringLiteral("127.0.0.1"), DefaultPort).ok());
    pane.applySnapshot(api.snapshot());

    QVERIFY(api.resume().ok());
    pane.applySnapshot(api.snapshot());
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("debug-halt"))->isEnabled());
    QVERIFY(!pane.findChild<QPushButton *>(QStringLiteral("debug-resume"))->isEnabled());
    QVERIFY(!pane.findChild<QPushButton *>(QStringLiteral("debug-step"))->isEnabled());
    QVERIFY(!pane.findChild<QPushButton *>(QStringLiteral("debug-monitor-send"))->isEnabled());

    pane.findChild<QPushButton *>(QStringLiteral("debug-halt"))->click();
    QVERIFY(api.calls.contains(QStringLiteral("halt")));
    pane.applySnapshot(api.snapshot());
    QVERIFY(!pane.findChild<QPushButton *>(QStringLiteral("debug-halt"))->isEnabled());
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("debug-resume"))->isEnabled());

    DebugSnapshot failed = api.snapshot();
    failed.hasError = true;
    failed.error = QStringLiteral("模拟错误");
    pane.applySnapshot(failed);
    auto *error = pane.findChild<QLabel *>(QStringLiteral("debug-error"));
    QVERIFY(!error->isHidden());
    QCOMPARE(error->text(), QStringLiteral("模拟错误"));

    const DebugSnapshot clean = api.snapshot();
    pane.applySnapshot(clean);
    QVERIFY(error->isHidden());

    pane.applyLog(DebugLogEvent{0, QStringLiteral("warning"), QStringLiteral("小心")});
    pane.applyLog(DebugLogEvent{0, QStringLiteral("error"), QStringLiteral("坏了")});
    auto *log = pane.findChild<QPlainTextEdit *>(QStringLiteral("debug-log"));
    QVERIFY(log->toPlainText().contains(QStringLiteral("警告")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("小心")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("错误")));

    pane.showOverflow(3);
    auto *notice = pane.findChild<QLabel *>(QStringLiteral("debug-notice"));
    QVERIFY(!notice->isHidden());
    QVERIFY(notice->text().contains(QStringLiteral("3")));
}

void TestGui::paneSettings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Settings settings(dir.filePath(QStringLiteral("egt-cpp.ini")));
    settings.setValue(QStringLiteral("debug/host"), QStringLiteral("10.0.0.5"));
    settings.setValue(QStringLiteral("debug/port"), 4242);
    settings.setValue(QStringLiteral("debug/memoryAddress"), QStringLiteral("0x20001000"));
    settings.setValue(QStringLiteral("debug/memoryLength"), 32);
    settings.setValue(QStringLiteral("debug/breakpointAddress"), QStringLiteral("0x20000200"));
    settings.setValue(QStringLiteral("debug/breakpointHardware"), 0);
    settings.setValue(QStringLiteral("debug/monitorCommand"), QStringLiteral("help"));

    FakeDebugApi api;
    DebugPane pane(&api, &settings);
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("debug-host"))->text(),
             QStringLiteral("10.0.0.5"));
    QCOMPARE(pane.findChild<QSpinBox *>(QStringLiteral("debug-port"))->value(), 4242);
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("debug-memory-address"))->text(),
             QStringLiteral("0x20001000"));
    QCOMPARE(pane.findChild<QSpinBox *>(QStringLiteral("debug-memory-length"))->value(), 32);
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("debug-breakpoint-address"))->text(),
             QStringLiteral("0x20000200"));
    QCOMPARE(pane.findChild<QComboBox *>(QStringLiteral("debug-breakpoint-type"))
                 ->currentData()
                 .toBool(),
             false);
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("debug-monitor-command"))->text(),
             QStringLiteral("help"));

    pane.findChild<QLineEdit *>(QStringLiteral("debug-host"))->setText(QStringLiteral("10.0.0.6"));
    pane.findChild<QSpinBox *>(QStringLiteral("debug-port"))->setValue(5000);
    pane.findChild<QPushButton *>(QStringLiteral("debug-connect"))->click();
    QCOMPARE(settings.stringValue(QStringLiteral("debug/host")), QStringLiteral("10.0.0.6"));
    QCOMPARE(settings.intValue(QStringLiteral("debug/port"), 0), 5000);

    pane.applySnapshot(api.snapshot());
    pane.findChild<QLineEdit *>(QStringLiteral("debug-memory-address"))
        ->setText(QStringLiteral("0x20002000"));
    pane.findChild<QSpinBox *>(QStringLiteral("debug-memory-length"))->setValue(16);
    pane.findChild<QPushButton *>(QStringLiteral("debug-memory-read"))->click();
    QCOMPARE(settings.stringValue(QStringLiteral("debug/memoryAddress")),
             QStringLiteral("0x20002000"));
    QCOMPARE(settings.intValue(QStringLiteral("debug/memoryLength"), 0), 16);

    pane.findChild<QLineEdit *>(QStringLiteral("debug-breakpoint-address"))
        ->setText(QStringLiteral("0x20000300"));
    pane.findChild<QComboBox *>(QStringLiteral("debug-breakpoint-type"))->setCurrentIndex(1);
    pane.findChild<QPushButton *>(QStringLiteral("debug-breakpoint-add"))->click();
    QCOMPARE(settings.stringValue(QStringLiteral("debug/breakpointAddress")),
             QStringLiteral("0x20000300"));
    QCOMPARE(settings.intValue(QStringLiteral("debug/breakpointHardware"), 0), 1);

    pane.findChild<QLineEdit *>(QStringLiteral("debug-monitor-command"))
        ->setText(QStringLiteral("reg pc"));
    pane.findChild<QPushButton *>(QStringLiteral("debug-monitor-send"))->click();
    QCOMPARE(settings.stringValue(QStringLiteral("debug/monitorCommand")),
             QStringLiteral("reg pc"));
}

void TestGui::moduleActivateDeactivate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    FakeHost host;
    auto settings = std::make_shared<Settings>(dir.filePath(QStringLiteral("egt-cpp.ini")));
    settings->setValue(QStringLiteral("debug/host"), QStringLiteral("192.0.2.10"));
    settings->setValue(QStringLiteral("debug/port"), 4444);
    host.registry.add<Settings>(settings);

    auto module = egt::createDebugModule();
    QCOMPARE(module->id(), QStringLiteral("debug"));
    QCOMPARE(module->title(), QStringLiteral("GDB 调试"));

    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.at(0).spec.id, QStringLiteral("debug.main"));
    QVERIFY(host.panes.at(0).widget != nullptr);
    auto *pane = qobject_cast<DebugPane *>(host.panes.at(0).widget);
    QVERIFY(pane != nullptr);
    // Activation adds the pane; it never opens a socket by itself.
    QVERIFY(!pane->snapshot().connected);
    QCOMPARE(pane->snapshot().state, DebugState::Disconnected);
    QCOMPARE(pane->findChild<QLineEdit *>(QStringLiteral("debug-host"))->text(),
             QStringLiteral("192.0.2.10"));
    QCOMPARE(pane->findChild<QSpinBox *>(QStringLiteral("debug-port"))->value(), 4444);

    module->deactivate();
    QVERIFY(host.panes.isEmpty());
    module->deactivate();
    QVERIFY(host.panes.isEmpty());

    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.at(0).spec.id, QStringLiteral("debug.main"));
    module->deactivate();
    QVERIFY(host.panes.isEmpty());
}

} // namespace egt::debug::test

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    int status = 0;
    {
        egt::debug::test::TestDomain test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        egt::debug::test::TestService test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        egt::debug::test::TestIntegration test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        egt::debug::test::TestBridge test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        egt::debug::test::TestGui test;
        status |= QTest::qExec(&test, argc, argv);
    }
    return status;
}

#include "tst_debug.moc"
