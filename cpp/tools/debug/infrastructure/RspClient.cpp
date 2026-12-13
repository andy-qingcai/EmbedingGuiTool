#include "infrastructure/RspClient.h"

#include "domain/DebugError.h"
#include "domain/RspCodec.h"

#include <QElapsedTimer>

#include <algorithm>

namespace egt::debug {

namespace {
constexpr int MaxConsoleLines = 512;
}

RspClient::RspClient(GdbSocket &socket, RspOptions options)
    : m_socket(socket), m_options(options)
{
    if (m_options.requestTimeoutMs <= 0) {
        throw std::invalid_argument("requestTimeoutMs must be > 0");
    }
    if (m_options.maxRetries < 0) {
        throw std::invalid_argument("maxRetries must be >= 0");
    }
}

QByteArray RspClient::request(const QByteArray &payload)
{
    const QByteArray packet = encodePacket(payload);
    for (int attempt = 0; attempt <= m_options.maxRetries; ++attempt) {
        m_socket.write(packet);
        try {
            std::optional<QByteArray> reply = receivePacket(m_options.requestTimeoutMs);
            if (!reply.has_value()) {
                throw DebugError(DebugErrorKind::Timeout,
                                 QStringLiteral("等待 GDB Server 回复超时（%1 毫秒）")
                                     .arg(m_options.requestTimeoutMs));
            }
            return *reply;
        } catch (const NakSignal &) {
            // The server asked for a retransmission; send the same packet again.
        }
    }
    throw DebugError(DebugErrorKind::Protocol,
                     QStringLiteral("GDB Server 没有接受请求（重传后仍失败）"));
}

std::optional<QByteArray> RspClient::requestOptional(const QByteArray &payload, int waitMs)
{
    const QByteArray packet = encodePacket(payload);
    for (int attempt = 0; attempt <= m_options.maxRetries; ++attempt) {
        m_socket.write(packet);
        try {
            return receivePacket(std::max(waitMs, 1));
        } catch (const NakSignal &) {
            // Retransmit only on an explicit NAK.
        }
    }
    throw DebugError(DebugErrorKind::Protocol,
                     QStringLiteral("GDB Server 没有接受请求（重传后仍失败）"));
}

std::optional<QByteArray> RspClient::receiveOptional(int waitMs)
{
    try {
        return receivePacket(std::max(waitMs, 1));
    } catch (const NakSignal &) {
        // A raw interrupt is not a request that can be retransmitted; report
        // "no reply" so the caller can try its fallback.
        return std::nullopt;
    }
}

void RspClient::writeRaw(const QByteArray &bytes)
{
    m_socket.write(bytes);
}

QStringList RspClient::takeConsole()
{
    QStringList lines = m_console;
    m_console.clear();
    return lines;
}

void RspClient::clearConsole()
{
    m_console.clear();
}

bool RspClient::readMore(int timeoutMs)
{
    if (!m_socket.waitForData(timeoutMs)) {
        return false;
    }
    m_buffer.append(m_socket.readAvailable());
    if (m_buffer.size() > MaxPacketBytes) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("GDB Server 的回复过长（超过 %1 字节）").arg(MaxPacketBytes));
    }
    return true;
}

std::optional<QByteArray> RspClient::receivePacket(int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    const int deadlineMs = std::max(timeoutMs, 1);
    int badPackets = 0;

    for (;;) {
        if (!m_buffer.isEmpty()) {
            const char first = m_buffer.at(0);
            if (first == AckByte) {
                m_buffer.remove(0, 1);
                continue;
            }
            if (first == NakByte) {
                m_buffer.remove(0, 1);
                throw NakSignal();
            }
            if (first != PacketStart) {
                const int start = m_buffer.indexOf(PacketStart);
                if (start > 0) {
                    m_buffer.remove(0, start);
                    continue;
                }
                const auto byte = static_cast<unsigned char>(first);
                throw DebugError(DebugErrorKind::Protocol,
                                 QStringLiteral("收到意外的字节：0x%1")
                                     .arg(byte, 2, 16, QLatin1Char('0')));
            }
            const int end = m_buffer.indexOf(PacketEnd, 1);
            if (end >= 0 && m_buffer.size() >= end + 3) {
                const QByteArray complete = m_buffer.left(end + 3);
                m_buffer.remove(0, end + 3);
                DecodedPacket decoded;
                try {
                    decoded = decodePacket(complete);
                } catch (const DebugError &error) {
                    if (error.kind() != DebugErrorKind::Checksum
                        && error.kind() != DebugErrorKind::Protocol) {
                        throw;
                    }
                    // A frame we could not verify: NAK it and wait for the
                    // server's retransmission. Our own request is not resent.
                    m_socket.write(QByteArray(1, NakByte));
                    ++badPackets;
                    if (badPackets > m_options.maxRetries) {
                        throw DebugError(DebugErrorKind::Checksum,
                                         QStringLiteral("GDB Server 的回复连续校验 / 解析失败"));
                    }
                    continue;
                }
                m_socket.write(QByteArray(1, AckByte));
                if (isConsolePayload(decoded.payload)) {
                    noteConsole(decoded.payload.mid(1));
                    continue;
                }
                return decoded.payload;
            }
        }
        const int remaining = deadlineMs - static_cast<int>(timer.elapsed());
        if (remaining <= 0) {
            return std::nullopt;
        }
        if (!readMore(remaining)) {
            return std::nullopt;
        }
    }
}

bool RspClient::isConsolePayload(const QByteArray &payload)
{
    if (!payload.startsWith('O')) {
        return false;
    }
    const QByteArray rest = payload.mid(1);
    if (rest.size() % 2 != 0) {
        return false;
    }
    for (char byte : rest) {
        const bool hex = (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f')
            || (byte >= 'A' && byte <= 'F');
        if (!hex) {
            return false;
        }
    }
    return true;
}

void RspClient::noteConsole(const QByteArray &hexText)
{
    const QByteArray raw = QByteArray::fromHex(hexText);
    m_console.append(QString::fromUtf8(raw));
    while (m_console.size() > MaxConsoleLines) {
        m_console.removeFirst();
    }
}

} // namespace egt::debug
