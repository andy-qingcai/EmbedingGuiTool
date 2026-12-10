#pragma once

#include "domain/RttError.h"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>

class QElapsedTimer;

namespace egt::rtt {

// ---- framing constants ---------------------------------------------------------

inline constexpr char AckByte = '+';
inline constexpr char NakByte = '-';
inline constexpr char PacketStart = '$';
inline constexpr char PacketEnd = '#';
inline constexpr char EscapeByte = '}';
inline constexpr char RleByte = '*';

/// An RSP packet is small; a reply larger than this means something is wrong.
inline constexpr int MaxPacketBytes = 1 << 20;

/// The bytes side of one GDB Server connection (a socket in production, a
/// scripted double in tests). ``read`` returns the bytes that arrived within
/// ``timeoutMs``; an empty result means the peer closed the connection.
class RttTransport {
public:
    virtual ~RttTransport() = default;
    virtual void write(const QByteArray &data) = 0;
    virtual QByteArray read(int size, int timeoutMs) = 0;
    virtual void close() = 0;
};

// ---- pure codec ----------------------------------------------------------------

/// The 8-bit sum of the transmitted payload bytes.
quint8 checksum(const QByteArray &payload);

/// Escape the four bytes the framing cannot carry literally.
QByteArray escapePayload(const QByteArray &data);

/// Undo escaping and GDB run-length encoding on a received payload.
QByteArray decodePayload(const QByteArray &raw);

/// ``$payload#xx`` with escaping and checksum applied to the transmitted bytes.
QByteArray encodePacket(const QByteArray &payload);

struct DecodedPacket {
    QByteArray payload;
    int consumed = 0;
};

/// Decode one packet at ``raw[0]``; trailing bytes are left for the caller.
DecodedPacket decodePacket(const QByteArray &raw);

QByteArray readMemoryCommand(quint64 address, int length);
QByteArray writeMemoryCommand(quint64 address, const QByteArray &data);

/// Hex reply of ``m`` -> bytes (throws RspRemote for an ``E`` reply).
QByteArray parseMemoryReply(const QByteArray &payload);

/// ``OK`` of ``M``; anything else is an error.
void parseWriteReply(const QByteArray &payload);

/// ``qSupported`` reply (``key=value;key;...``) as a map.
QMap<QString, QString> parseSupportedReply(const QByteArray &payload);

/// The text of a ``?`` stop reply (``S05``/``T05...``/``W00``); ``E`` throws.
QString parseStopReply(const QByteArray &payload);

// ---- one request at a time over a transport ------------------------------------

struct GdbRspOptions {
    int timeoutMs = 2000;
    int maxRetries = 3;
    int chunkSize = 1024;
    int consoleLimit = 64;
};

/// Synchronous RSP client. ``request`` sends a packet, skips ACKs and console
/// (``O``) packets, verifies the checksum, ACKs a good packet (NAKs a bad one)
/// and retries a NAKed request a bounded number of times.
class GdbRspClient {
public:
    explicit GdbRspClient(RttTransport &transport, GdbRspOptions options = {});

    QByteArray request(const QByteArray &payload);

    /// Read ``length`` bytes in ``m`` requests of at most ``chunkSize`` bytes.
    QByteArray readMemory(quint64 address, int length, int chunkSize = -1);

    /// Write ``data`` in ``M`` requests of at most ``chunkSize`` bytes.
    void writeMemory(quint64 address, const QByteArray &data, int chunkSize = -1);

    /// ``qSupported``; a server that does not answer costs an empty map.
    QMap<QString, QString> querySupported();

    /// Send ``?`` and return the stop-reply text.
    QString stopReason();

    /// The one query J-Link GDB Server needs before ``m``/``M``. No ``?``:
    /// this tool reads memory without halting the device.
    QMap<QString, QString> handshake();

    /// Text the server sent out-of-band in ``O`` packets, oldest first.
    QStringList console() const;

private:
    class NakSignal;

    QByteArray receivePacket(int timeoutMs);
    void readMore(qint64 deadlineNs, QElapsedTimer &timer);
    QByteArray accept(const QByteArray &packet);
    static bool isConsole(const QByteArray &payload);
    void noteConsole(const QByteArray &hexText);

    RttTransport &m_transport;
    GdbRspOptions m_options;
    QByteArray m_buffer;
    QStringList m_console;
};

} // namespace egt::rtt
