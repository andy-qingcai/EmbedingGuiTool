#pragma once

#include "infrastructure/GdbSocket.h"

#include <QByteArray>
#include <QStringList>

#include <optional>

namespace egt::debug {

struct RspOptions {
    /// How long one request waits for its reply.
    int requestTimeoutMs = 2000;
    /// Retransmissions after a NAK (never after a timeout: a continue timeout
    /// is a normal outcome, and resending it would move the target twice).
    int maxRetries = 3;
};

/// One-request-at-a-time GDB Remote Serial Protocol client over a GdbSocket.
///
/// ``request`` writes a packet, skips ACK and console (``O``) packets, verifies
/// the checksum, acknowledges a good packet and NAKs a bad one. ``requestOptional``
/// returns nullopt when no reply arrived in the window instead of throwing:
/// that is how ``vCont;c`` is acknowledged without blocking until the target
/// stops.
class RspClient {
public:
    explicit RspClient(GdbSocket &socket, RspOptions options = {});

    QByteArray request(const QByteArray &payload);
    std::optional<QByteArray> requestOptional(const QByteArray &payload, int waitMs);

    /// Wait for a server-initiated packet (e.g. the stop reply triggered by
    /// the 0x03 interrupt byte).
    std::optional<QByteArray> receiveOptional(int waitMs);

    /// Write raw bytes outside a packet (the interrupt byte).
    void writeRaw(const QByteArray &bytes);

    /// Console text the server sent in ``O`` packets since the last drain.
    QStringList takeConsole();
    void clearConsole();

private:
    class NakSignal {
    };

    std::optional<QByteArray> receivePacket(int timeoutMs);
    bool readMore(int timeoutMs);
    static bool isConsolePayload(const QByteArray &payload);
    void noteConsole(const QByteArray &hexText);

    GdbSocket &m_socket;
    RspOptions m_options;
    QByteArray m_buffer;
    QStringList m_console;
};

} // namespace egt::debug
