#include "application/DebugDtos.h"
#include "application/DebugFacade.h"
#include "application/DebugService.h"
#include "core/Settings.h"
#include "domain/DebugError.h"
#include "domain/ElfSymbols.h"
#include "domain/RspCodec.h"
#include "infrastructure/GdbSession.h"
#include "infrastructure/SourceLocator.h"
#include "infrastructure/SymbolSource.h"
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
#include <QFile>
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

#include <algorithm>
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

// ---- synthetic ELF fixtures ----------------------------------------------------

quint64 alignUp(quint64 value, quint64 alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

void appendU16(QByteArray &out, quint16 value)
{
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
}

void appendU64(QByteArray &out, quint64 value)
{
    for (int shift = 0; shift < 64; shift += 8) {
        out.append(static_cast<char>((value >> shift) & 0xFF));
    }
}

/// One entry the fixture builder writes into .symtab / .dynsym.
struct FixtureSymbol {
    QByteArray name;
    quint64 value = 0;
    quint64 size = 0;
    quint8 type = 0;
    quint8 bind = 0;
    quint16 section = 1;
};

QVector<FixtureSymbol> fixtureSymbols()
{
    return {
        {QByteArray("main"), 0x1001, 0x10, 2, 1, 1},   // Thumb FUNC
        {QByteArray("helper"), 0x1011, 0x0E, 2, 0, 1}, // Thumb FUNC
        {QByteArray("tick"), 0x1021, 0, 0, 1, 1},      // unsized NOTYPE
        {QByteArray("tail"), 0x1031, 0, 0, 0, 1},      // unsized NOTYPE
        {QByteArray("tiny"), 0x1101, 4, 0, 1, 1},      // sized NOTYPE
        {QByteArray("buffer"), 0x2000, 16, 1, 1, 1},   // OBJECT, not a function
    };
}

/// A minimal ELF32/ELF64 little-endian image with four section headers:
/// null, .text, .symtab (or .dynsym), .strtab. Enough for the symbol reader,
/// not runnable.
QByteArray buildSymbolElf(int bits, const QVector<FixtureSymbol> &symbols,
                          quint32 symbolSectionType = 2)
{
    const bool is64 = bits == 64;
    const quint64 ehsize = is64 ? 64 : 52;
    const quint64 shentsize = is64 ? 64 : 40;
    const quint64 symsize = is64 ? 24 : 16;
    const quint64 shoff = alignUp(ehsize, 8);
    const quint32 sectionCount = 4;
    const quint64 symtabOffset = shoff + sectionCount * shentsize;

    QByteArray strtab("\0", 1);
    QHash<QByteArray, quint32> nameOffsets;
    for (const FixtureSymbol &symbol : symbols) {
        if (symbol.name.isEmpty() || nameOffsets.contains(symbol.name)) {
            continue;
        }
        nameOffsets.insert(symbol.name, static_cast<quint32>(strtab.size()));
        strtab.append(symbol.name);
        strtab.append('\0');
    }

    QByteArray symtab(static_cast<qsizetype>(is64 ? 24 : 16), '\0');
    for (const FixtureSymbol &symbol : symbols) {
        const quint32 nameOffset = nameOffsets.value(symbol.name, 0);
        const quint8 info = static_cast<quint8>((symbol.bind << 4) | symbol.type);
        if (is64) {
            appendU32(symtab, nameOffset);
            symtab.append(static_cast<char>(info));
            symtab.append('\0');
            appendU16(symtab, symbol.section);
            appendU64(symtab, symbol.value);
            appendU64(symtab, symbol.size);
        } else {
            appendU32(symtab, nameOffset);
            appendU32(symtab, static_cast<quint32>(symbol.value));
            appendU32(symtab, static_cast<quint32>(symbol.size));
            symtab.append(static_cast<char>(info));
            symtab.append('\0');
            appendU16(symtab, symbol.section);
        }
    }
    const quint64 strtabOffset = symtabOffset + static_cast<quint64>(symtab.size());

    QByteArray image;
    image.append("\x7f" "ELF", 4);
    image.append(static_cast<char>(is64 ? 2 : 1));
    image.append(static_cast<char>(1)); // little endian
    image.append(static_cast<char>(1)); // EV_CURRENT
    image.append(9, '\0');              // e_ident padding
    appendU16(image, 2);                // e_type ET_EXEC
    appendU16(image, static_cast<quint16>(is64 ? 183 : 40));
    appendU32(image, 1); // e_version
    if (is64) {
        appendU64(image, 0); // e_entry
        appendU64(image, 0); // e_phoff
        appendU64(image, shoff);
        appendU32(image, 0); // e_flags
    } else {
        appendU32(image, 0); // e_entry
        appendU32(image, 0); // e_phoff
        appendU32(image, static_cast<quint32>(shoff));
        appendU32(image, 0); // e_flags
    }
    appendU16(image, static_cast<quint16>(ehsize));
    appendU16(image, 0); // e_phentsize
    appendU16(image, 0); // e_phnum
    appendU16(image, static_cast<quint16>(shentsize));
    appendU16(image, static_cast<quint16>(sectionCount));
    appendU16(image, 0); // e_shstrndx (names are not read)
    Q_ASSERT(static_cast<quint64>(image.size()) == ehsize);
    while (static_cast<quint64>(image.size()) < shoff) {
        image.append('\0');
    }

    image.append(static_cast<qsizetype>(shentsize), '\0'); // section 0

    auto appendSection = [&](quint32 type, quint64 offset, quint64 size, quint32 link,
                             quint64 entsize) {
        if (is64) {
            appendU32(image, 0); // sh_name
            appendU32(image, type);
            appendU64(image, 0); // sh_flags
            appendU64(image, 0); // sh_addr
            appendU64(image, offset);
            appendU64(image, size);
            appendU32(image, link);
            appendU32(image, 0); // sh_info
            appendU64(image, 4); // sh_addralign
            appendU64(image, entsize);
        } else {
            appendU32(image, 0);
            appendU32(image, type);
            appendU32(image, 0); // sh_flags
            appendU32(image, 0); // sh_addr
            appendU32(image, static_cast<quint32>(offset));
            appendU32(image, static_cast<quint32>(size));
            appendU32(image, link);
            appendU32(image, 0); // sh_info
            appendU32(image, 4); // sh_addralign
            appendU32(image, static_cast<quint32>(entsize));
        }
    };

    appendSection(1, 0, 0, 0, 0); // .text
    appendSection(symbolSectionType, symtabOffset, static_cast<quint64>(symtab.size()), 3,
                  symsize);
    appendSection(3, strtabOffset, static_cast<quint64>(strtab.size()), 0, 0);
    Q_ASSERT(static_cast<quint64>(image.size()) == symtabOffset);
    image.append(symtab);
    image.append(strtab);
    return image;
}

QString writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return {};
    }
    file.write(bytes);
    file.close();
    return path;
}

QString writeScript(const QString &path, const QByteArray &body)
{
    QByteArray script("#!/bin/sh\n");
    script.append(body);
    if (writeFile(path, script).isEmpty()) {
        return {};
    }
    QFile::setPermissions(path,
                          QFile::permissions(path) | QFileDevice::ExeOwner
                              | QFileDevice::ExeGroup | QFileDevice::ExeOther);
    return path;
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
// Domain: ELF symbol table (ELF32/64 little-endian)
// ---------------------------------------------------------------------------

class TestElfDomain : public QObject {
    Q_OBJECT
private slots:
    void parsesElf32();
    void parsesElf64();
    void symbolLookupAndThumb();
    void rejectsMalformed();
    void fallsBackToDynsym();
};

void TestElfDomain::parsesElf32()
{
    const QByteArray image = buildSymbolElf(32, fixtureSymbols());
    const ElfSymbolTable table = parseElfSymbols(image);
    QVERIFY2(table.valid, qPrintable(table.error));
    QVERIFY(!table.is64Bit);
    QVERIFY(!table.truncated);
    QCOMPARE(table.tableName, QStringLiteral(".symtab"));
    QCOMPARE(table.size(), 6);
    QCOMPARE(table.symbols.at(0).name, QStringLiteral("main"));
    QCOMPARE(table.symbols.at(0).value, quint64(0x1001));
    QCOMPARE(table.symbols.at(0).size, quint64(0x10));
    QCOMPARE(table.symbols.at(0).type, quint8(2));
    QCOMPARE(table.symbols.at(0).bind, quint8(1));
    QCOMPARE(table.symbols.at(0).sectionIndex, quint16(1));
    QVERIFY(table.symbols.at(0).thumbBit());
    QCOMPARE(table.symbols.at(0).address(), quint64(0x1000));
    QCOMPARE(table.symbols.at(5).name, QStringLiteral("buffer"));
    QCOMPARE(table.symbols.at(5).type, quint8(1));
    QVERIFY(!table.symbols.at(5).functionLike());

    QCOMPARE(formatCodeAddress(0x1000), QStringLiteral("0x00001000"));
    QCOMPARE(formatCodeAddress(0x100000000ULL), QStringLiteral("0x0000000100000000"));
    QCOMPARE(elfSymbolTypeName(2), QStringLiteral("FUNC"));
    QCOMPARE(elfSymbolBindName(1), QStringLiteral("GLOBAL"));

    // Empty names (section symbols) are not useful in a bounded picker.
    const QVector<FixtureSymbol> unnamed{
        {QByteArray(), 0x1200, 0x10, 3, 0, 1},
        {QByteArray("named"), 0x1301, 0x10, 2, 1, 1},
    };
    const ElfSymbolTable namedOnly =
        parseElfSymbols(buildSymbolElf(32, unnamed));
    QVERIFY(namedOnly.valid);
    QCOMPARE(namedOnly.size(), 1);
    QCOMPARE(namedOnly.symbols.first().name, QStringLiteral("named"));
}

void TestElfDomain::parsesElf64()
{
    const QByteArray image = buildSymbolElf(64, fixtureSymbols());
    const ElfSymbolTable table = parseElfSymbols(image);
    QVERIFY2(table.valid, qPrintable(table.error));
    QVERIFY(table.is64Bit);
    QCOMPARE(table.tableName, QStringLiteral(".symtab"));
    QCOMPARE(table.size(), 6);
    QCOMPARE(table.symbols.at(0).name, QStringLiteral("main"));
    QCOMPARE(table.symbols.at(0).address(), quint64(0x1000));
    QCOMPARE(table.symbols.at(4).name, QStringLiteral("tiny"));
    QCOMPARE(table.symbols.at(4).size, quint64(4));
}

void TestElfDomain::symbolLookupAndThumb()
{
    const ElfSymbolTable table = parseElfSymbols(buildSymbolElf(32, fixtureSymbols()));
    QVERIFY(table.valid);

    const ElfSymbol *main = table.findSymbolByName(QStringLiteral("main"));
    QVERIFY(main != nullptr);
    QCOMPARE(main->name, QStringLiteral("main"));
    QVERIFY(table.findSymbolByName(QStringLiteral("missing")) == nullptr);
    QVERIFY(table.findSymbolByName(QString()) == nullptr);

    struct Case {
        quint64 address;
        const char *name;
    };
    const Case cases[] = {
        {0x1000, "main"},  {0x1001, "main"}, {0x1008, "main"},  {0x100F, "main"},
        {0x1010, "helper"}, {0x1018, "helper"}, {0x1020, "tick"}, {0x102F, "tick"},
        {0x1030, "tail"},  {0x10FF, "tail"},  {0x1100, "tiny"},  {0x1103, "tiny"},
    };
    for (const Case &entry : cases) {
        const ElfSymbol *symbol = table.functionAt(entry.address);
        QVERIFY2(symbol != nullptr, qPrintable(QStringLiteral("no symbol at 0x%1")
                                                   .arg(entry.address, 0, 16)));
        QCOMPARE(symbol->name, QString::fromLatin1(entry.name));
    }

    // A sized symbol ends at value + size; an unsized one ends at the next
    // code symbol. Addresses in gaps must not be attributed to a neighbour.
    QVERIFY(table.functionAt(0x101E) == nullptr); // helper ends at 0x101E
    QVERIFY(table.functionAt(0x1104) == nullptr);
    QVERIFY(table.functionAt(0x2000) == nullptr); // OBJECT is not a function
    QVERIFY(table.functionAt(0) == nullptr);
    QVERIFY(table.functionAt(0x0FFFFFFF) == nullptr);
    QCOMPARE(normalizeCodeAddress(0x1001), quint64(0x1000));

    // An undefined duplicate must not shadow a defined symbol.
    const QVector<FixtureSymbol> duplicates{
        {QByteArray("main"), 0, 0, 0, 1, 0},
        {QByteArray("main"), 0x1001, 0x10, 2, 1, 1},
    };
    const ElfSymbolTable duplicateTable =
        parseElfSymbols(buildSymbolElf(32, duplicates));
    QVERIFY(duplicateTable.valid);
    const ElfSymbol *defined = duplicateTable.findSymbolByName(QStringLiteral("main"));
    QVERIFY(defined != nullptr);
    QVERIFY(defined->defined());
    QCOMPARE(defined->address(), quint64(0x1000));
}

void TestElfDomain::rejectsMalformed()
{
    QVERIFY(!parseElfSymbols(QByteArray()).valid);
    QVERIFY(parseElfSymbols(QByteArray()).error.contains(QStringLiteral("短")));

    QByteArray badMagic = buildSymbolElf(32, fixtureSymbols());
    badMagic[1] = 'X';
    QVERIFY(!parseElfSymbols(badMagic).valid);
    QVERIFY(parseElfSymbols(badMagic).error.contains(QStringLiteral("魔数")));

    QByteArray badClass = buildSymbolElf(32, fixtureSymbols());
    badClass[4] = 3;
    QVERIFY(!parseElfSymbols(badClass).valid);
    QVERIFY(parseElfSymbols(badClass).error.contains(QStringLiteral("ELF 类型")));

    QByteArray bigEndian = buildSymbolElf(32, fixtureSymbols());
    bigEndian[5] = 2;
    QVERIFY(!parseElfSymbols(bigEndian).valid);
    QVERIFY(parseElfSymbols(bigEndian).error.contains(QStringLiteral("小端")));

    const QByteArray valid = buildSymbolElf(32, fixtureSymbols());
    QVERIFY(!parseElfSymbols(valid.left(20)).valid);
    QVERIFY(parseElfSymbols(valid.left(20)).error.contains(QStringLiteral("文件头")));

    // Cutting the string table makes its section run past EOF.
    const ElfSymbolTable truncated = parseElfSymbols(valid.left(valid.size() - 8));
    QVERIFY(!truncated.valid);
    QVERIFY(!truncated.error.isEmpty());

    const ElfSymbolTable noSymbols =
        parseElfSymbols(buildSymbolElf(32, fixtureSymbols(), 1));
    QVERIFY(!noSymbols.valid);
    QVERIFY(noSymbols.error.contains(QStringLiteral(".symtab")));

    // Only the reserved null entry: structurally valid, no symbols.
    const ElfSymbolTable empty = parseElfSymbols(buildSymbolElf(32, {}));
    QVERIFY2(empty.valid, qPrintable(empty.error));
    QCOMPARE(empty.size(), 0);
}

void TestElfDomain::fallsBackToDynsym()
{
    const ElfSymbolTable table =
        parseElfSymbols(buildSymbolElf(32, fixtureSymbols(), 11));
    QVERIFY2(table.valid, qPrintable(table.error));
    QCOMPARE(table.tableName, QStringLiteral(".dynsym"));
    QCOMPARE(table.size(), 6);
    QVERIFY(table.findSymbolByName(QStringLiteral("main")) != nullptr);
}

// ---------------------------------------------------------------------------
// Infrastructure: file-backed symbol source and external addr2line locator
// ---------------------------------------------------------------------------

class TestSymbolInfrastructure : public QObject {
    Q_OBJECT
private slots:
    void symbolSourceLoadsFile();
    void symbolSourceFailsHonestly();
    void addr2lineRunsWithExpectedArguments();
    void addr2lineMissingToolFails();
    void addr2lineTimeoutAndExitFail();
    void addr2lineParsesUnknownAndMalformed();
};

void TestSymbolInfrastructure::symbolSourceLoadsFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("firmware.elf"));
    QVERIFY(!writeFile(path, buildSymbolElf(64, fixtureSymbols())).isEmpty());

    SymbolSource source;
    const ElfSymbolTable table = source.load(path);
    QVERIFY2(table.valid, qPrintable(table.error));
    QVERIFY(table.is64Bit);
    QCOMPARE(table.size(), 6);

    const ElfSymbolTable relative = source.load(QString());
    QVERIFY(!relative.valid);
    QVERIFY(relative.error.contains(QStringLiteral("路径")));
}

void TestSymbolInfrastructure::symbolSourceFailsHonestly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SymbolSource source;

    const ElfSymbolTable missing =
        source.load(dir.filePath(QStringLiteral("does-not-exist.elf")));
    QVERIFY(!missing.valid);
    QVERIFY(missing.error.contains(QStringLiteral("打不开")));

    const QString truncatedPath = dir.filePath(QStringLiteral("truncated.elf"));
    const QByteArray image = buildSymbolElf(32, fixtureSymbols());
    QVERIFY(!writeFile(truncatedPath, image.left(image.size() - 8)).isEmpty());
    const ElfSymbolTable truncated = source.load(truncatedPath);
    QVERIFY(!truncated.valid);
    QVERIFY(!truncated.error.isEmpty());
}

void TestSymbolInfrastructure::addr2lineRunsWithExpectedArguments()
{
#ifdef Q_OS_WIN
    QSKIP("POSIX shell scripts are not available on Windows");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString argsPath = dir.filePath(QStringLiteral("args.txt"));
    const QString scriptPath = dir.filePath(QStringLiteral("fake-addr2line"));
    const QString script =
        QStringLiteral("printf '%s\\n' \"$@\" > \"%1\"\n"
                       "printf 'fake_function\\nsrc/fake.c:42\\n'\n")
            .arg(argsPath);
    QVERIFY(!writeScript(scriptPath, script.toUtf8()).isEmpty());

    SourceLocator locator(QStringLiteral("/tmp/example.elf"), scriptPath, 2000);
    QCOMPARE(locator.toolPath(), scriptPath);
    const SourceLocation location = locator.locate(0x1001);
    QVERIFY2(location.lookupOk, qPrintable(location.error));
    QVERIFY(location.error.isEmpty());
    QVERIFY(location.hasFunction);
    QCOMPARE(location.function, QStringLiteral("fake_function"));
    QVERIFY(location.hasSource);
    QCOMPARE(location.file, QStringLiteral("src/fake.c"));
    QCOMPARE(location.line, 42);
    QCOMPARE(location.address, quint64(0x1000));

    QFile argsFile(argsPath);
    QVERIFY(argsFile.open(QIODevice::ReadOnly));
    const QStringList args =
        QString::fromUtf8(argsFile.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(args.size(), 5);
    QCOMPARE(args.at(0), QStringLiteral("-f"));
    QCOMPARE(args.at(1), QStringLiteral("-C"));
    QCOMPARE(args.at(2), QStringLiteral("-e"));
    QCOMPARE(args.at(3), QStringLiteral("/tmp/example.elf"));
    QCOMPARE(args.at(4), QStringLiteral("0x00001000"));

    SourceLocator defaultTool(QStringLiteral("/tmp/example.elf"));
    QCOMPARE(defaultTool.toolPath(), QStringLiteral("addr2line"));
    const SourceLocation noElf = SourceLocator(QString(), scriptPath, 1000).locate(0x10);
    QVERIFY(!noElf.lookupOk);
    QVERIFY(noElf.error.contains(QStringLiteral("还没有加载 ELF")));
}

void TestSymbolInfrastructure::addr2lineMissingToolFails()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString missing = dir.filePath(QStringLiteral("no-such-addr2line"));
    SourceLocator locator(QStringLiteral("/tmp/example.elf"), missing, 1000);
    const SourceLocation location = locator.locate(0x1000);
    QVERIFY(!location.lookupOk);
    QVERIFY(location.error.contains(QStringLiteral("无法启动")));
    QVERIFY(!location.hasSource);
}

void TestSymbolInfrastructure::addr2lineTimeoutAndExitFail()
{
#ifdef Q_OS_WIN
    QSKIP("POSIX shell scripts are not available on Windows");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString slowPath = dir.filePath(QStringLiteral("slow-addr2line"));
    QVERIFY(!writeScript(slowPath, QByteArray("exec sleep 5\n")).isEmpty());
    SourceLocator slow(QStringLiteral("/tmp/example.elf"), slowPath, 100);
    QElapsedTimer timer;
    timer.start();
    const SourceLocation timedOut = slow.locate(0x1000);
    QVERIFY(timer.elapsed() < 3000);
    QVERIFY(!timedOut.lookupOk);
    QVERIFY(timedOut.error.contains(QStringLiteral("100 毫秒")));

    const QString failPath = dir.filePath(QStringLiteral("failing-addr2line"));
    QVERIFY(!writeScript(failPath, QByteArray("printf 'boom\\n' >&2\nexit 3\n")).isEmpty());
    SourceLocator failing(QStringLiteral("/tmp/example.elf"), failPath, 1000);
    const SourceLocation failed = failing.locate(0x1000);
    QVERIFY(!failed.lookupOk);
    QVERIFY(failed.error.contains(QStringLiteral("退出码 3")));
    QVERIFY(failed.error.contains(QStringLiteral("boom")));
}

void TestSymbolInfrastructure::addr2lineParsesUnknownAndMalformed()
{
#ifdef Q_OS_WIN
    QSKIP("POSIX shell scripts are not available on Windows");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString unknownPath = dir.filePath(QStringLiteral("unknown-addr2line"));
    QVERIFY(!writeScript(unknownPath, QByteArray("printf '??\\n??:0\\n'\n")).isEmpty());
    SourceLocator unknown(QStringLiteral("/tmp/example.elf"), unknownPath, 1000);
    const SourceLocation unresolved = unknown.locate(0x1000);
    QVERIFY(unresolved.lookupOk);
    QVERIFY(!unresolved.hasFunction);
    QVERIFY(!unresolved.hasSource);
    QVERIFY(unresolved.error.isEmpty());

    const QString malformedPath = dir.filePath(QStringLiteral("malformed-addr2line"));
    QVERIFY(!writeScript(malformedPath, QByteArray("printf 'only-one-line\\n'\n")).isEmpty());
    SourceLocator malformed(QStringLiteral("/tmp/example.elf"), malformedPath, 1000);
    const SourceLocation bad = malformed.locate(0x1000);
    QVERIFY(!bad.lookupOk);
    QVERIFY(bad.error.contains(QStringLiteral("无法解析")));

    const QString colonPath = dir.filePath(QStringLiteral("colon-addr2line"));
    QVERIFY(!writeScript(colonPath,
                         QByteArray("printf 'fn\\nC:/src/main.c:7 (discriminator 1)\\n'\n"))
                 .isEmpty());
    SourceLocator colon(QStringLiteral("/tmp/example.elf"), colonPath, 1000);
    const SourceLocation windows = colon.locate(0x1000);
    QVERIFY(windows.lookupOk);
    QVERIFY(windows.hasSource);
    QCOMPARE(windows.file, QStringLiteral("C:/src/main.c"));
    QCOMPARE(windows.line, 7);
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
// Application: ELF symbols, PC source location, honest tool failures
// ---------------------------------------------------------------------------

namespace {

class FakeSourceLocator final : public SourceLocatorPort {
public:
    SourceLocation templateLocation;
    QVector<quint64> lookups;

    SourceLocation locate(quint64 address) override
    {
        const quint64 normalized = normalizeCodeAddress(address);
        lookups.append(normalized);
        SourceLocation location = templateLocation;
        location.address = normalized;
        return location;
    }
};

class FakeLocatorFactory final : public SourceLocatorFactoryPort {
public:
    SourceLocation templateLocation;
    QString lastElfPath;
    QString lastToolPath;
    QVector<FakeSourceLocator *> locators;

    std::unique_ptr<SourceLocatorPort> create(const QString &elfPath,
                                              const QString &toolPath) override
    {
        lastElfPath = elfPath;
        lastToolPath = toolPath;
        auto locator = std::make_unique<FakeSourceLocator>();
        locator->templateLocation = templateLocation;
        locators.append(locator.get());
        return locator;
    }
};

} // namespace

class TestElfService : public QObject {
    Q_OBJECT
private slots:
    void loadsSymbolsAndResolvesPc();
    void notConfiguredIsHonest();
    void missingAddr2lineSurfacesInSnapshot();
};

void TestElfService::loadsSymbolsAndResolvesPc()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString elfPath = dir.filePath(QStringLiteral("firmware.elf"));
    QVERIFY(!writeFile(elfPath, buildSymbolElf(32, fixtureSymbols())).isEmpty());

    FakeGdbServer server;
    QVERIFY(server.start());
    GdbSessionOptions options;
    options.connectTimeoutMs = 1000;
    options.requestTimeoutMs = 1000;
    options.continueAckMs = 300;
    options.interruptTimeoutMs = 1000;

    auto factory = std::make_unique<FakeLocatorFactory>();
    FakeLocatorFactory *factoryRaw = factory.get();
    factory->templateLocation.lookupOk = true;
    factory->templateLocation.hasFunction = true;
    factory->templateLocation.hasSource = true;
    factory->templateLocation.function = QStringLiteral("main");
    factory->templateLocation.file = QStringLiteral("src/main.c");
    factory->templateLocation.line = 42;

    DebugService service(std::make_unique<GdbDebugSessionFactory>(options),
                         std::make_unique<SymbolSource>(), std::move(factory));

    QVERIFY(service.loadElf(elfPath, QStringLiteral("/opt/fake/addr2line")).ok());
    QVERIFY(waitUntil([&] { return service.symbolInfo().loaded; }));
    const DebugSymbolInfo info = service.symbolInfo();
    QCOMPARE(info.path, elfPath);
    QCOMPARE(info.count, 6);
    QCOMPARE(info.tableName, QStringLiteral(".symtab"));
    QVERIFY(!info.is64Bit);
    QVERIFY(info.error.isEmpty());
    QVERIFY(info.revision > 0);
    QCOMPARE(factoryRaw->lastElfPath, elfPath);
    QCOMPARE(factoryRaw->lastToolPath, QStringLiteral("/opt/fake/addr2line"));
    QCOMPARE(factoryRaw->locators.size(), 1);

    QCOMPARE(service.symbols(QStringLiteral("MA"), 10).size(), 1);
    QCOMPARE(service.symbols(QStringLiteral("MA"), 10).first().name, QStringLiteral("main"));
    QCOMPARE(service.symbols(QString(), 2).size(), 2);
    QCOMPARE(service.symbols(QString(), 10000).size(), 6);
    QCOMPARE(service.symbols(QString(), 0).size(), 0);
    const std::optional<ElfSymbol> main = service.functionAt(0x1001);
    QVERIFY(main.has_value());
    QCOMPARE(main->name, QStringLiteral("main"));
    QCOMPARE(main->address(), quint64(0x1000));
    const std::optional<ElfSymbol> helper = service.functionAt(0x1010);
    QVERIFY(helper.has_value());
    QCOMPARE(helper->name, QStringLiteral("helper"));
    QVERIFY(!service.functionAt(0x9999).has_value());

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), server.port()).ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.connected && snapshot.state == DebugState::Halted
            && snapshot.pc.valid && snapshot.pc.symbol == QStringLiteral("main");
    }));
    {
        const DebugSnapshot snapshot = service.snapshot();
        QCOMPARE(snapshot.pc.address, quint64(0x1000));
        QCOMPARE(snapshot.pc.symbolAddress, quint64(0x1000));
        QCOMPARE(snapshot.pc.offset, qint64(0));
        QVERIFY(snapshot.pc.hasSource);
        QCOMPARE(snapshot.pc.function, QStringLiteral("main"));
        QCOMPARE(snapshot.pc.file, QStringLiteral("src/main.c"));
        QCOMPARE(snapshot.pc.line, 42);
        QVERIFY(snapshot.pc.error.isEmpty());
    }
    FakeSourceLocator *locator = factoryRaw->locators.first();
    QVERIFY(locator->lookups.contains(0x1000));

    QVERIFY(service.step().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.pc.valid && snapshot.pc.address == 0x1002;
    }));
    {
        const DebugSnapshot snapshot = service.snapshot();
        QCOMPARE(snapshot.pc.symbol, QStringLiteral("main"));
        QCOMPARE(snapshot.pc.offset, qint64(2));
    }
    QVERIFY(locator->lookups.contains(0x1002));

    // The target stops in helper on the next halt (raw value keeps Thumb).
    server.setRegister(15, 0x1011);
    QVERIFY(service.resume().ok());
    QVERIFY(waitUntil([&] { return service.snapshot().running; }));
    QVERIFY(service.halt().ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return !snapshot.running && snapshot.pc.valid
            && snapshot.pc.symbol == QStringLiteral("helper");
    }));
    QCOMPARE(service.snapshot().pc.address, quint64(0x1010));
    QCOMPARE(service.snapshot().pc.offset, qint64(0));
    QVERIFY(locator->lookups.contains(0x1010));

    const quint64 previousRevision = service.symbolInfo().revision;
    QVERIFY(service.clearElf().ok());
    QVERIFY(waitUntil([&] {
        return !service.symbolInfo().loaded && service.symbolInfo().revision > previousRevision;
    }));
    QVERIFY(service.symbols().isEmpty());
    QVERIFY(!service.functionAt(0x1000).has_value());
    {
        const DebugSnapshot snapshot = service.snapshot();
        QVERIFY(snapshot.pc.valid);
        QVERIFY(snapshot.pc.symbol.isEmpty());
        QVERIFY(!snapshot.pc.hasSource);
        QVERIFY(snapshot.pc.error.isEmpty());
    }

    QVERIFY(service.loadElf(dir.filePath(QStringLiteral("missing.elf")), QString()).ok());
    QVERIFY(waitUntil([&] {
        return service.symbolInfo().error.contains(QStringLiteral("失败"));
    }));
    QVERIFY(!service.symbolInfo().loaded);

    QVERIFY(service.disconnect().ok());
    service.shutdown();
    server.stop();
}

void TestElfService::notConfiguredIsHonest()
{
    DebugService service(std::make_unique<GdbDebugSessionFactory>(GdbSessionOptions{}));
    const DebugRequestResult result = service.loadElf(QStringLiteral("/tmp/anything.elf"));
    QCOMPARE(result.status, DebugRequestResult::Status::Failed);
    QVERIFY(!result.ok());
    QVERIFY(result.message.contains(QStringLiteral("符号加载器")));
    QVERIFY(service.symbols().isEmpty());
    QVERIFY(!service.functionAt(0x1000).has_value());
    QVERIFY(!service.symbolInfo().loaded);
    service.shutdown();
}

void TestElfService::missingAddr2lineSurfacesInSnapshot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString elfPath = dir.filePath(QStringLiteral("firmware.elf"));
    QVERIFY(!writeFile(elfPath, buildSymbolElf(32, fixtureSymbols())).isEmpty());

    FakeGdbServer server;
    QVERIFY(server.start());
    GdbSessionOptions options;
    options.connectTimeoutMs = 1000;
    options.requestTimeoutMs = 1000;
    options.continueAckMs = 300;
    options.interruptTimeoutMs = 1000;

    DebugService service(std::make_unique<GdbDebugSessionFactory>(options),
                         std::make_unique<SymbolSource>(),
                         std::make_unique<Addr2LineLocatorFactory>());
    const QString missingTool = dir.filePath(QStringLiteral("no-such-addr2line"));
    QVERIFY(service.loadElf(elfPath, missingTool).ok());
    QVERIFY(waitUntil([&] { return service.symbolInfo().loaded; }));

    QVERIFY(service.connect(QStringLiteral("127.0.0.1"), server.port()).ok());
    QVERIFY(waitUntil([&] {
        const DebugSnapshot snapshot = service.snapshot();
        return snapshot.connected && snapshot.pc.valid
            && snapshot.pc.symbol == QStringLiteral("main") && !snapshot.pc.error.isEmpty();
    }));
    const DebugSnapshot snapshot = service.snapshot();
    QVERIFY(!snapshot.pc.hasSource);
    QVERIFY(snapshot.pc.error.contains(QStringLiteral("无法启动")));
    // The ELF symbol layer still works even when addr2line is unusable.
    QVERIFY(service.symbolInfo().loaded);
    QVERIFY(!service.symbols().isEmpty());

    QVERIFY(service.disconnect().ok());
    service.shutdown();
    server.stop();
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
        symbolTable = {
            ElfSymbol{QStringLiteral("main"), 0x1001, 0x10, 2, 1, 1},
            ElfSymbol{QStringLiteral("helper"), 0x1011, 0x0F, 2, 0, 1},
            ElfSymbol{QStringLiteral("buffer"), 0x2000, 16, 1, 1, 1},
        };
        symbolState.count = static_cast<int>(symbolTable.size());
    }

    DebugSnapshot state;
    QStringList calls;
    QVector<QPair<quint64, int>> reads;
    QVector<QPair<quint64, QByteArray>> writes;
    QVector<QPair<quint64, bool>> setBreakpoints;
    QVector<QPair<quint64, bool>> clearBreakpoints;
    QVector<QPair<QString, QString>> elfLoads;
    QVector<ElfSymbol> symbolTable;
    DebugSymbolInfo symbolState;
    QStringList monitors;
    int elfClears = 0;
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
        state.pc = DebugPcInfo{};
        state.pc.valid = true;
        state.pc.address = 0x1000;
        state.pc.symbol = QStringLiteral("main");
        state.pc.symbolAddress = 0x1000;
        state.pc.offset = 0;
        state.pc.hasSource = true;
        state.pc.function = QStringLiteral("main");
        state.pc.file = QStringLiteral("src/main.c");
        state.pc.line = 42;
        return DebugRequestResult::success();
    }

    DebugRequestResult disconnect() override
    {
        calls.append(QStringLiteral("disconnect"));
        state.connected = false;
        state.running = false;
        state.state = DebugState::Disconnected;
        state.hasStop = false;
        state.pc = DebugPcInfo{};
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
        if (state.pc.valid) {
            state.pc.address += 2;
            state.pc.offset += 2;
        }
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

    DebugRequestResult loadElf(const QString &path, const QString &addr2linePath) override
    {
        calls.append(QStringLiteral("loadElf"));
        elfLoads.append({path.trimmed(), addr2linePath});
        if (path.trimmed().isEmpty()) {
            return DebugRequestResult::failure(DebugRequestResult::Status::InvalidArgument,
                                               QStringLiteral("ELF 文件路径不能为空"));
        }
        symbolState.loaded = true;
        symbolState.path = path.trimmed();
        symbolState.tableName = QStringLiteral(".symtab");
        symbolState.is64Bit = false;
        symbolState.truncated = false;
        symbolState.error.clear();
        symbolState.count = static_cast<int>(symbolTable.size());
        ++symbolState.revision;
        state.symbols = symbolState;
        return DebugRequestResult::success();
    }

    DebugRequestResult clearElf() override
    {
        calls.append(QStringLiteral("clearElf"));
        ++elfClears;
        const quint64 revision = symbolState.revision + 1;
        symbolState = DebugSymbolInfo{};
        symbolState.revision = revision;
        state.symbols = symbolState;
        if (state.pc.valid) {
            state.pc.symbol.clear();
            state.pc.symbolAddress = 0;
            state.pc.offset = 0;
            state.pc.hasSource = false;
            state.pc.function.clear();
            state.pc.file.clear();
            state.pc.line = 0;
            state.pc.error.clear();
        } else {
            state.pc = DebugPcInfo{};
        }
        return DebugRequestResult::success();
    }

    DebugSymbolInfo symbolInfo() const override { return symbolState; }

    QVector<ElfSymbol> symbols(const QString &filter, int limit) const override
    {
        const int wanted = std::clamp(limit, 0, MaxSymbolRows);
        QVector<ElfSymbol> matches;
        if (!symbolState.loaded || wanted == 0) {
            return matches;
        }
        const QString needle = filter.trimmed();
        for (const ElfSymbol &symbol : symbolTable) {
            if (!needle.isEmpty() && !symbol.name.contains(needle, Qt::CaseInsensitive)) {
                continue;
            }
            matches.append(symbol);
            if (matches.size() >= wanted) {
                break;
            }
        }
        return matches;
    }

    std::optional<ElfSymbol> functionAt(quint64 address) const override
    {
        if (!symbolState.loaded) {
            return std::nullopt;
        }
        const quint64 target = normalizeCodeAddress(address);
        const ElfSymbol *best = nullptr;
        for (const ElfSymbol &symbol : symbolTable) {
            if (!symbol.functionLike() || symbol.name.isEmpty() || !symbol.defined()) {
                continue;
            }
            const quint64 start = symbol.address();
            if (start <= target && (best == nullptr || start > best->address())) {
                best = &symbol;
            }
        }
        if (best == nullptr) {
            return std::nullopt;
        }
        if (best->size > 0 && target >= best->address() + best->size) {
            return std::nullopt;
        }
        return *best;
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
    void paneElfSymbolsAndPc();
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

void TestGui::paneElfSymbolsAndPc()
{
    FakeDebugApi api;
    DebugPane pane(&api);
    QVERIFY(api.connect(QStringLiteral("127.0.0.1"), DefaultPort).ok());
    pane.applySnapshot(api.snapshot());

    auto *error = pane.findChild<QLabel *>(QStringLiteral("debug-error"));
    auto *elfPath = pane.findChild<QLineEdit *>(QStringLiteral("debug-elf-path"));
    auto *toolPath = pane.findChild<QLineEdit *>(QStringLiteral("debug-addr2line-path"));
    auto *loadButton = pane.findChild<QPushButton *>(QStringLiteral("debug-elf-load"));
    auto *clearButton = pane.findChild<QPushButton *>(QStringLiteral("debug-elf-clear"));
    auto *status = pane.findChild<QLabel *>(QStringLiteral("debug-elf-status"));
    auto *search = pane.findChild<QLineEdit *>(QStringLiteral("debug-symbol-search"));
    auto *searchButton =
        pane.findChild<QPushButton *>(QStringLiteral("debug-symbol-search-button"));
    auto *table = pane.findChild<QTableWidget *>(QStringLiteral("debug-symbol-table"));
    auto *symbolBreakpoint =
        pane.findChild<QPushButton *>(QStringLiteral("debug-symbol-breakpoint"));
    auto *pcLabel = pane.findChild<QLabel *>(QStringLiteral("debug-pc"));
    QVERIFY(elfPath != nullptr);
    QVERIFY(toolPath != nullptr);
    QVERIFY(loadButton != nullptr);
    QVERIFY(clearButton != nullptr);
    QVERIFY(status != nullptr);
    QVERIFY(search != nullptr);
    QVERIFY(searchButton != nullptr);
    QVERIFY(table != nullptr);
    QVERIFY(symbolBreakpoint != nullptr);
    QVERIFY(pcLabel != nullptr);
    QCOMPARE(toolPath->text(), QStringLiteral("addr2line"));
    QVERIFY(table->rowCount() == 0);
    QVERIFY(!clearButton->isEnabled());

    // An empty path is refused by the pane, not queued to the facade.
    loadButton->click();
    QVERIFY(!error->isHidden());
    QVERIFY(error->text().contains(QStringLiteral("路径")));
    QVERIFY(api.elfLoads.isEmpty());

    elfPath->setText(QStringLiteral("/tmp/firmware.elf"));
    toolPath->setText(QStringLiteral("/opt/tools/addr2line"));
    loadButton->click();
    QCOMPARE(api.elfLoads.size(), 1);
    QCOMPARE(api.elfLoads.first().first, QStringLiteral("/tmp/firmware.elf"));
    QCOMPARE(api.elfLoads.first().second, QStringLiteral("/opt/tools/addr2line"));
    QVERIFY(error->isHidden());
    QCOMPARE(table->rowCount(), 3);
    pane.applySnapshot(api.snapshot());
    QVERIFY(clearButton->isEnabled());
    QVERIFY(status->text().contains(QStringLiteral("3 个符号")));
    QVERIFY(status->text().contains(QStringLiteral(".symtab")));

    // Search filters by name and shows the Thumb-cleared address.
    search->setText(QStringLiteral("HELP"));
    searchButton->click();
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("helper"));
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("0x00001010"));
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("FUNC"));
    QCOMPARE(table->item(0, 4)->text(), QStringLiteral("LOCAL"));
    QCOMPARE(table->item(0, 5)->text(), QStringLiteral("1"));

    table->selectRow(0);
    QVERIFY(symbolBreakpoint->isEnabled());
    symbolBreakpoint->click();
    QCOMPARE(api.setBreakpoints.size(), 1);
    QCOMPARE(api.setBreakpoints.first().first, quint64(0x1010));
    QVERIFY(api.setBreakpoints.first().second);
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("debug-breakpoint-address"))->text(),
             QStringLiteral("0x00001010"));
    pane.applySnapshot(api.snapshot());
    auto *breakpointTable =
        pane.findChild<QTableWidget *>(QStringLiteral("debug-breakpoint-table"));
    QCOMPARE(breakpointTable->rowCount(), 1);
    QCOMPARE(breakpointTable->item(0, 0)->text(), QStringLiteral("0x1010"));

    // The current PC shows the covering symbol and the addr2line answer.
    QVERIFY(pcLabel->text().contains(QStringLiteral("0x00001000")));
    QVERIFY(pcLabel->text().contains(QStringLiteral("main")));
    QVERIFY(pcLabel->text().contains(QStringLiteral("src/main.c:42")));

    pane.findChild<QPushButton *>(QStringLiteral("debug-step"))->click();
    pane.applySnapshot(api.snapshot());
    QVERIFY(pcLabel->text().contains(QStringLiteral("0x00001002")));
    QVERIFY(pcLabel->text().contains(QStringLiteral("main+0x2")));

    // Clearing empties the table and the PC no longer claims a symbol.
    clearButton->click();
    QCOMPARE(api.elfClears, 1);
    QCOMPARE(table->rowCount(), 0);
    pane.applySnapshot(api.snapshot());
    QVERIFY(!clearButton->isEnabled());
    QVERIFY(status->text().contains(QStringLiteral("未加载")));
    QVERIFY(!pcLabel->text().contains(QStringLiteral("main")));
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
    settings.setValue(QStringLiteral("debug/elfPath"), QStringLiteral("/firmware/app.elf"));
    settings.setValue(QStringLiteral("debug/addr2linePath"),
                      QStringLiteral("/opt/tools/addr2line"));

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
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("debug-elf-path"))->text(),
             QStringLiteral("/firmware/app.elf"));
    QCOMPARE(pane.findChild<QLineEdit *>(QStringLiteral("debug-addr2line-path"))->text(),
             QStringLiteral("/opt/tools/addr2line"));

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

    pane.findChild<QLineEdit *>(QStringLiteral("debug-elf-path"))
        ->setText(QStringLiteral("/firmware/new.elf"));
    pane.findChild<QLineEdit *>(QStringLiteral("debug-addr2line-path"))
        ->setText(QStringLiteral("/usr/bin/addr2line"));
    pane.findChild<QPushButton *>(QStringLiteral("debug-elf-load"))->click();
    QCOMPARE(settings.stringValue(QStringLiteral("debug/elfPath")),
             QStringLiteral("/firmware/new.elf"));
    QCOMPARE(settings.stringValue(QStringLiteral("debug/addr2linePath")),
             QStringLiteral("/usr/bin/addr2line"));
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
        egt::debug::test::TestElfDomain test;
        status |= QTest::qExec(&test, argc, argv);
    }
    {
        egt::debug::test::TestSymbolInfrastructure test;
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
        egt::debug::test::TestElfService test;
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
