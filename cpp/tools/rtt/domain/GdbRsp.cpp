#include "domain/GdbRsp.h"

#include <QElapsedTimer>

#include <algorithm>
#include <stdexcept>

namespace egt::rtt {

namespace {

bool isHexDigit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return c - 'A' + 10;
}

QByteArray fromHex(const QByteArray &text)
{
    QByteArray out;
    out.reserve(text.size() / 2);
    for (int i = 0; i + 1 < text.size(); i += 2) {
        out.append(static_cast<char>((hexValue(text.at(i)) << 4) | hexValue(text.at(i + 1))));
    }
    return out;
}

QString twoDigitHex(quint8 value)
{
    return QStringLiteral("%1").arg(value, 2, 16, QLatin1Char('0'));
}

QByteArray remoteMessage(const QByteArray &payload)
{
    const QString text = QString::fromUtf8(payload);
    return QStringLiteral("GDB Server 返回错误：%1")
        .arg(text.isEmpty() ? QStringLiteral("(空)") : text)
        .toUtf8();
}

} // namespace

class GdbRspClient::NakSignal {
};

quint8 checksum(const QByteArray &payload)
{
    quint32 sum = 0;
    for (char byte : payload) {
        sum += static_cast<unsigned char>(byte);
    }
    return static_cast<quint8>(sum & 0xFF);
}

QByteArray escapePayload(const QByteArray &data)
{
    QByteArray out;
    out.reserve(data.size() + data.size() / 8);
    for (char byte : data) {
        if (byte == PacketEnd || byte == PacketStart || byte == EscapeByte || byte == RleByte) {
            out.append(EscapeByte);
            out.append(static_cast<char>(byte ^ 0x20));
        } else {
            out.append(byte);
        }
    }
    return out;
}

QByteArray decodePayload(const QByteArray &raw)
{
    QByteArray out;
    out.reserve(raw.size());
    int index = 0;
    while (index < raw.size()) {
        const char byte = raw.at(index);
        if (byte == EscapeByte) {
            ++index;
            if (index >= raw.size()) {
                throw RttError(RttErrorKind::RspProtocol, QStringLiteral("转义字节后没有内容"));
            }
            out.append(static_cast<char>(raw.at(index) ^ 0x20));
        } else if (byte == RleByte) {
            ++index;
            if (index >= raw.size()) {
                throw RttError(RttErrorKind::RspProtocol, QStringLiteral("重复标记后没有计数"));
            }
            if (out.isEmpty()) {
                throw RttError(RttErrorKind::RspProtocol, QStringLiteral("重复标记前没有字节"));
            }
            const int count = static_cast<unsigned char>(raw.at(index)) - 29;
            if (count < 0) {
                throw RttError(RttErrorKind::RspProtocol,
                               QStringLiteral("重复计数无效：%1")
                                   .arg(static_cast<int>(static_cast<unsigned char>(raw.at(index)))));
            }
            out.append(QByteArray(count, out.at(out.size() - 1)));
        } else {
            out.append(byte);
        }
        ++index;
    }
    return out;
}

QByteArray encodePacket(const QByteArray &payload)
{
    const QByteArray escaped = escapePayload(payload);
    QByteArray out;
    out.reserve(escaped.size() + 4);
    out.append(PacketStart);
    out.append(escaped);
    out.append(PacketEnd);
    out.append(twoDigitHex(checksum(escaped)).toLatin1());
    return out;
}

DecodedPacket decodePacket(const QByteArray &raw)
{
    if (raw.isEmpty() || raw.at(0) != PacketStart) {
        throw RttError(RttErrorKind::RspProtocol, QStringLiteral("数据包不以 '$' 开始"));
    }
    const int end = raw.indexOf(PacketEnd, 1);
    if (end < 0) {
        throw RttError(RttErrorKind::RspProtocol, QStringLiteral("数据包缺少 '#' 结束符"));
    }
    if (raw.size() < end + 3) {
        throw RttError(RttErrorKind::RspProtocol, QStringLiteral("数据包缺少校验和"));
    }
    const char high = raw.at(end + 1);
    const char low = raw.at(end + 2);
    if (!isHexDigit(high) || !isHexDigit(low)) {
        throw RttError(RttErrorKind::RspProtocol,
                       QStringLiteral("校验和不是十六进制：%1")
                           .arg(QString::fromLatin1(raw.mid(end + 1, 2))));
    }
    const quint8 expected = static_cast<quint8>((hexValue(high) << 4) | hexValue(low));
    const QByteArray transmitted = raw.mid(1, end - 1);
    const quint8 actual = checksum(transmitted);
    if (actual != expected) {
        throw RttError(RttErrorKind::RspChecksum,
                       QStringLiteral("校验和不符：包内 %1，实际 %2")
                           .arg(twoDigitHex(expected), twoDigitHex(actual)));
    }
    return DecodedPacket{decodePayload(transmitted), end + 3};
}

QByteArray readMemoryCommand(quint64 address, int length)
{
    if (length < 0) {
        throw std::invalid_argument("length must be >= 0");
    }
    return QByteArray("m") + QByteArray::number(address, 16) + QByteArray(",")
        + QByteArray::number(length, 16);
}

QByteArray writeMemoryCommand(quint64 address, const QByteArray &data)
{
    return QByteArray("M") + QByteArray::number(address, 16) + QByteArray(",")
        + QByteArray::number(data.size(), 16) + QByteArray(":") + data.toHex();
}

QByteArray parseMemoryReply(const QByteArray &payload)
{
    if (payload.startsWith('E')) {
        throw RttError(RttErrorKind::RspRemote, QString::fromUtf8(remoteMessage(payload)));
    }
    if (payload.isEmpty()) {
        throw RttError(RttErrorKind::RspProtocol, QStringLiteral("读内存的回复是空的"));
    }
    if (payload.size() % 2 != 0) {
        throw RttError(RttErrorKind::RspProtocol,
                       QStringLiteral("读内存的十六进制回复长度是奇数：%1").arg(payload.size()));
    }
    for (char byte : payload) {
        if (!isHexDigit(byte)) {
            throw RttError(RttErrorKind::RspProtocol, QStringLiteral("读内存的回复不是十六进制"));
        }
    }
    return fromHex(payload);
}

void parseWriteReply(const QByteArray &payload)
{
    if (payload == "OK") {
        return;
    }
    if (payload.startsWith('E')) {
        throw RttError(RttErrorKind::RspRemote, QString::fromUtf8(remoteMessage(payload)));
    }
    throw RttError(RttErrorKind::RspProtocol,
                   QStringLiteral("写内存的回复不是 OK：%1").arg(QString::fromUtf8(payload)));
}

QMap<QString, QString> parseSupportedReply(const QByteArray &payload)
{
    QMap<QString, QString> features;
    if (payload.startsWith('E')) {
        return features;
    }
    const QString text = QString::fromUtf8(payload);
    const QStringList parts = text.split(QLatin1Char(';'));
    for (const QString &part : parts) {
        if (part.isEmpty()) {
            continue;
        }
        const int separator = part.indexOf(QLatin1Char('='));
        if (separator < 0) {
            features.insert(part, QString());
        } else {
            features.insert(part.left(separator), part.mid(separator + 1));
        }
    }
    return features;
}

QString parseStopReply(const QByteArray &payload)
{
    if (payload.startsWith('E')) {
        throw RttError(RttErrorKind::RspRemote, QString::fromUtf8(remoteMessage(payload)));
    }
    if (payload.isEmpty()) {
        throw RttError(RttErrorKind::RspProtocol, QStringLiteral("停止原因的回复是空的"));
    }
    return QString::fromUtf8(payload);
}

GdbRspClient::GdbRspClient(RttTransport &transport, GdbRspOptions options)
    : m_transport(transport), m_options(options)
{
    if (m_options.timeoutMs <= 0) {
        throw std::invalid_argument("timeoutMs must be > 0");
    }
    if (m_options.maxRetries < 0) {
        throw std::invalid_argument("maxRetries must be >= 0");
    }
    if (m_options.chunkSize < 1) {
        throw std::invalid_argument("chunkSize must be >= 1");
    }
    if (m_options.consoleLimit < 1) {
        m_options.consoleLimit = 1;
    }
}

QByteArray GdbRspClient::request(const QByteArray &payload)
{
    const QByteArray packet = encodePacket(payload);
    for (int attempt = 0; attempt <= m_options.maxRetries; ++attempt) {
        m_transport.write(packet);
        try {
            return receivePacket(m_options.timeoutMs);
        } catch (const NakSignal &) {
            // The server asked for a retransmission; send the same packet again.
        }
    }
    throw RttError(RttErrorKind::RspProtocol,
                   QStringLiteral("GDB Server 没有接受请求（重传后仍失败）"));
}

void GdbRspClient::readMore(qint64 deadlineNs, QElapsedTimer &timer)
{
    const qint64 remainingNs = deadlineNs - timer.nsecsElapsed();
    if (remainingNs <= 0) {
        throw RttError(RttErrorKind::RspTimeout, QStringLiteral("等待 GDB Server 回复超时"));
    }
    const int remainingMs = static_cast<int>(std::max<qint64>(remainingNs / 1000000, 1));
    const QByteArray data = m_transport.read(4096, remainingMs);
    if (data.isEmpty()) {
        throw RttError(RttErrorKind::RspConnection, QStringLiteral("GDB Server 关闭了连接"));
    }
    m_buffer.append(data);
    if (m_buffer.size() > MaxPacketBytes) {
        throw RttError(RttErrorKind::RspProtocol, QStringLiteral("GDB Server 的回复过长"));
    }
}

QByteArray GdbRspClient::receivePacket(int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    const qint64 deadlineNs = static_cast<qint64>(timeoutMs) * 1000000;
    int badChecksums = 0;
    for (;;) {
        if (!m_buffer.isEmpty()) {
            const char first = m_buffer.at(0);
            if (first == AckByte || first == NakByte) {
                m_buffer.remove(0, 1);
                if (first == NakByte) {
                    throw NakSignal();
                }
                continue;
            }
            if (first != PacketStart) {
                throw RttError(RttErrorKind::RspProtocol,
                               QStringLiteral("收到意外的字节：%1")
                                   .arg(static_cast<int>(static_cast<unsigned char>(first)), 4, 16,
                                        QLatin1Char('0')));
            }
            const int end = m_buffer.indexOf(PacketEnd, 1);
            if (end >= 0 && m_buffer.size() >= end + 3) {
                const QByteArray complete = m_buffer.left(end + 3);
                m_buffer.remove(0, end + 3);
                QByteArray payload;
                try {
                    payload = accept(complete);
                } catch (const RttError &error) {
                    if (error.kind() != RttErrorKind::RspChecksum) {
                        throw;
                    }
                    // The *server* sent a frame we could not verify: NAK it and
                    // wait for its retransmission. Our own request is not resent
                    // here - a received '-' is what does that.
                    m_transport.write(QByteArray(1, NakByte));
                    ++badChecksums;
                    if (badChecksums > m_options.maxRetries) {
                        throw RttError(RttErrorKind::RspChecksum,
                                       QStringLiteral("GDB Server 的回复校验和连续不符"));
                    }
                    continue;
                }
                if (isConsole(payload)) {
                    noteConsole(payload.mid(1));
                    continue;
                }
                return payload;
            }
        }
        readMore(deadlineNs, timer);
    }
}

QByteArray GdbRspClient::accept(const QByteArray &packet)
{
    const DecodedPacket decoded = decodePacket(packet);
    m_transport.write(QByteArray(1, AckByte));
    return decoded.payload;
}

bool GdbRspClient::isConsole(const QByteArray &payload)
{
    if (!payload.startsWith('O')) {
        return false;
    }
    const QByteArray rest = payload.mid(1);
    if (rest.size() % 2 != 0) {
        return false;
    }
    for (char byte : rest) {
        if (!isHexDigit(byte)) {
            return false;
        }
    }
    return true;
}

void GdbRspClient::noteConsole(const QByteArray &hexText)
{
    QString text;
    bool valid = hexText.size() % 2 == 0;
    for (char byte : hexText) {
        if (!isHexDigit(byte)) {
            valid = false;
            break;
        }
    }
    if (valid) {
        text = QString::fromUtf8(fromHex(hexText));
    } else {
        text = QString::fromUtf8(hexText);
    }
    m_console.append(text);
    while (m_console.size() > m_options.consoleLimit) {
        m_console.removeFirst();
    }
}

QStringList GdbRspClient::console() const
{
    return m_console;
}

QByteArray GdbRspClient::readMemory(quint64 address, int length, int chunkSize)
{
    if (length < 0) {
        throw std::invalid_argument("length must be >= 0");
    }
    if (length == 0) {
        return {};
    }
    const int step = chunkSize > 0 ? chunkSize : m_options.chunkSize;
    if (step < 1) {
        throw std::invalid_argument("chunkSize must be >= 1");
    }
    QByteArray out;
    while (out.size() < length) {
        const int want = std::min(step, static_cast<int>(length - out.size()));
        const QByteArray reply = request(readMemoryCommand(address + out.size(), want));
        const QByteArray data = parseMemoryReply(reply);
        if (data.isEmpty()) {
            break;
        }
        out.append(data);
        if (data.size() < want) {
            break;
        }
    }
    return out;
}

void GdbRspClient::writeMemory(quint64 address, const QByteArray &data, int chunkSize)
{
    if (data.isEmpty()) {
        return;
    }
    const int step = chunkSize > 0 ? chunkSize : m_options.chunkSize;
    if (step < 1) {
        throw std::invalid_argument("chunkSize must be >= 1");
    }
    int offset = 0;
    while (offset < data.size()) {
        const QByteArray block = data.mid(offset, step);
        const QByteArray reply = request(writeMemoryCommand(address + offset, block));
        parseWriteReply(reply);
        offset += block.size();
    }
}

QMap<QString, QString> GdbRspClient::querySupported()
{
    QByteArray reply;
    try {
        reply = request(QByteArray("qSupported"));
    } catch (const RttError &error) {
        if (error.kind() == RttErrorKind::RspTimeout) {
            return {};
        }
        throw;
    }
    return parseSupportedReply(reply);
}

QString GdbRspClient::stopReason()
{
    return parseStopReply(request(QByteArray("?")));
}

QMap<QString, QString> GdbRspClient::handshake()
{
    return querySupported();
}

} // namespace egt::rtt
