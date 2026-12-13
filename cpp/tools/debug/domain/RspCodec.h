#pragma once

#include "domain/DebugError.h"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVector>

#include <optional>

namespace egt::debug {

// ---- framing constants ---------------------------------------------------------

inline constexpr char AckByte = '+';
inline constexpr char NakByte = '-';
inline constexpr char PacketStart = '$';
inline constexpr char PacketEnd = '#';
inline constexpr char EscapeByte = '}';
inline constexpr char RleByte = '*';

/// An RSP packet is small; a reply larger than this means something is wrong.
inline constexpr int MaxPacketBytes = 1 << 20;

/// The GDB interrupt byte, sent outside a packet while the target runs.
inline constexpr char InterruptByte = '\x03';

// ---- pure codec ----------------------------------------------------------------

/// The 8-bit sum of the transmitted payload bytes.
quint8 checksum(const QByteArray &payload);

/// Escape the four bytes the framing cannot carry literally.
QByteArray escapePayload(const QByteArray &data);

/// Undo ``}`` escaping. GDB run-length encoding is not decoded: a literal
/// ``*`` is left in place (an escaped ``}*`` still round-trips).
QByteArray unescapePayload(const QByteArray &raw);

/// ``$payload#xx`` with escaping and checksum applied to the transmitted bytes.
QByteArray encodePacket(const QByteArray &payload);

struct DecodedPacket {
    QByteArray payload;
    int consumed = 0;
};

/// Decode one packet at ``raw[0]``; trailing bytes are left for the caller.
/// Throws DebugError(Protocol) or DebugError(Checksum).
DecodedPacket decodePacket(const QByteArray &raw);

// ---- stop replies --------------------------------------------------------------

enum class StopKind {
    Stopped,
    Exited,
    Terminated,
};

/// One ``S``/``T``/``W``/``X`` stop reply.
struct StopReply {
    StopKind kind = StopKind::Stopped;
    /// POSIX signal number (``S``/``T``) or exit code (``W``).
    int signal = 0;
    /// ``T`` key:value pairs, e.g. ``thread`` -> ``1``.
    QMap<QString, QString> info;
    QByteArray raw;

    bool stopped() const { return kind == StopKind::Stopped; }
    QString threadId() const { return info.value(QStringLiteral("thread")); }
};

/// Parse a ``S``/``T``/``W``/``X`` payload. ``E`` is a remote error.
StopReply parseStopReply(const QByteArray &payload);

/// True for payloads that start a stop reply; ``OK``/``E`` are not.
bool isStopReplyPayload(const QByteArray &payload);

/// ``SIGTRAP`` for 5; an unknown number stays numeric.
QString signalName(int signal);

/// A Chinese one-line summary, e.g. "已暂停：SIGTRAP（信号 05）".
QString describeStopReply(const StopReply &reply);

// ---- Cortex-M registers --------------------------------------------------------

inline constexpr int CortexMRegisterCount = 17;

/// r0..r12, sp, lr, pc, xpsr; out-of-range indices become ``r<index>``.
QString cortexMRegisterName(int index);

struct RegisterValue {
    QString name;
    quint32 value = 0;
};

struct RegisterSet {
    QVector<RegisterValue> registers;

    bool complete() const { return registers.size() >= CortexMRegisterCount; }
    std::optional<quint32> value(const QString &name) const;
};

/// Parse a ``g`` reply: 17 little-endian uint32 values. A shorter reply keeps
/// every complete 32-bit register it contains (Cortex-M servers occasionally
/// truncate); a trailing partial word is ignored.
RegisterSet parseRegisterReply(const QByteArray &payload);

// ---- memory --------------------------------------------------------------------

QByteArray readMemoryCommand(quint64 address, int length);
QByteArray writeMemoryCommand(quint64 address, const QByteArray &data);

/// Hex reply of ``m`` -> bytes; ``E`` throws Remote.
QByteArray parseMemoryReply(const QByteArray &payload);

/// A classic 16-bytes-per-line hex dump with an address column and ASCII aid.
QString formatHexDump(quint64 base, const QByteArray &data, int bytesPerLine = 16);

/// "0x20000000" or "536870912"; nullopt for anything else.
std::optional<quint64> parseAddressText(const QString &text);

/// Loose hex input: spaces, commas, colons, dashes and ``0x`` prefixes are
/// accepted. An empty string yields an empty array; malformed input sets
/// ``error`` and returns nullopt.
std::optional<QByteArray> parseHexBytes(const QString &text, QString *error = nullptr);

// ---- commands ------------------------------------------------------------------

enum class BreakpointType {
    Software = 0,
    Hardware = 1,
};

/// ``Z<kind>,<addr>,<size>`` (insert) or ``z<kind>,...`` (remove).
QByteArray breakpointCommand(BreakpointType type, quint64 address, int size, bool insert);

/// ``qRcmd,<hex of the UTF-8 command>``.
QByteArray monitorCommand(const QString &command);

QByteArray stopReasonCommand();      // ?
QByteArray readRegistersCommand();   // g
QByteArray continueCommand();        // vCont;c
QByteArray continueLegacyCommand();  // c
QByteArray stepCommand();            // vCont;s
QByteArray stepLegacyCommand();      // s
QByteArray haltCommand();            // vCont;t
QByteArray resetCommand();           // R00
QByteArray detachCommand();          // D
QByteArray supportedCommand();       // qSupported:...

/// ``qSupported`` reply (``key=value;key;...``) as a map.
QMap<QString, QString> parseSupportedReply(const QByteArray &payload);

} // namespace egt::debug
