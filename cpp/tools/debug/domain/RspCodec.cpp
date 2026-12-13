#include "domain/RspCodec.h"

#include <algorithm>

namespace egt::debug {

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

QString remoteMessage(const QByteArray &payload)
{
    const QString text = QString::fromUtf8(payload);
    return QStringLiteral("GDB Server 返回错误：%1")
        .arg(text.isEmpty() ? QStringLiteral("(空)") : text);
}

int parseTwoDigitHex(const QByteArray &payload, int offset, const QString &what)
{
    if (payload.size() < offset + 2) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("%1缺少两位十六进制数字").arg(what));
    }
    const char high = payload.at(offset);
    const char low = payload.at(offset + 1);
    if (!isHexDigit(high) || !isHexDigit(low)) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("%1不是十六进制：%2")
                             .arg(what, QString::fromLatin1(payload.mid(offset, 2))));
    }
    return (hexValue(high) << 4) | hexValue(low);
}

QString formatAddress(quint64 address, int width)
{
    return QString::number(address, 16).rightJustified(width, QLatin1Char('0'));
}

} // namespace

// ---- checksum / escaping -------------------------------------------------------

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

QByteArray unescapePayload(const QByteArray &raw)
{
    QByteArray out;
    out.reserve(raw.size());
    int index = 0;
    while (index < raw.size()) {
        const char byte = raw.at(index);
        if (byte == EscapeByte) {
            ++index;
            if (index >= raw.size()) {
                throw DebugError(DebugErrorKind::Protocol,
                                 QStringLiteral("转义字节后没有内容"));
            }
            out.append(static_cast<char>(raw.at(index) ^ 0x20));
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
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("数据包不以 '$' 开始"));
    }
    const int end = raw.indexOf(PacketEnd, 1);
    if (end < 0) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("数据包缺少 '#' 结束符"));
    }
    if (raw.size() < end + 3) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("数据包缺少校验和"));
    }
    const char high = raw.at(end + 1);
    const char low = raw.at(end + 2);
    if (!isHexDigit(high) || !isHexDigit(low)) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("校验和不是十六进制：%1")
                             .arg(QString::fromLatin1(raw.mid(end + 1, 2))));
    }
    const quint8 expected = static_cast<quint8>((hexValue(high) << 4) | hexValue(low));
    const QByteArray transmitted = raw.mid(1, end - 1);
    const quint8 actual = checksum(transmitted);
    if (actual != expected) {
        throw DebugError(DebugErrorKind::Checksum,
                         QStringLiteral("校验和不符：包内 %1，实际 %2")
                             .arg(twoDigitHex(expected), twoDigitHex(actual)));
    }
    return DecodedPacket{unescapePayload(transmitted), end + 3};
}

// ---- stop replies --------------------------------------------------------------

bool isStopReplyPayload(const QByteArray &payload)
{
    if (payload.size() < 2) {
        return false;
    }
    const char kind = payload.at(0);
    return kind == 'S' || kind == 'T' || kind == 'W' || kind == 'X';
}

StopReply parseStopReply(const QByteArray &payload)
{
    if (payload.startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteMessage(payload));
    }
    if (payload.isEmpty()) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("停止原因的回复是空的"));
    }
    StopReply reply;
    reply.raw = payload;
    switch (payload.at(0)) {
    case 'S':
        reply.kind = StopKind::Stopped;
        reply.signal = parseTwoDigitHex(payload, 1, QStringLiteral("停止信号"));
        return reply;
    case 'T': {
        reply.kind = StopKind::Stopped;
        reply.signal = parseTwoDigitHex(payload, 1, QStringLiteral("停止信号"));
        const QList<QByteArray> parts = payload.mid(3).split(';');
        for (const QByteArray &part : parts) {
            if (part.isEmpty()) {
                continue;
            }
            const int colon = part.indexOf(':');
            if (colon < 0) {
                reply.info.insert(QString::fromUtf8(part), QString());
            } else {
                reply.info.insert(QString::fromUtf8(part.left(colon)),
                                  QString::fromUtf8(part.mid(colon + 1)));
            }
        }
        return reply;
    }
    case 'W':
        reply.kind = StopKind::Exited;
        reply.signal = parseTwoDigitHex(payload, 1, QStringLiteral("退出码"));
        return reply;
    case 'X':
        reply.kind = StopKind::Terminated;
        reply.signal = parseTwoDigitHex(payload, 1, QStringLiteral("终止信号"));
        return reply;
    default:
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("不是停止回复：%1")
                             .arg(QString::fromUtf8(payload.left(24))));
    }
}

QString signalName(int signal)
{
    switch (signal) {
    case 1:
        return QStringLiteral("SIGHUP");
    case 2:
        return QStringLiteral("SIGINT");
    case 3:
        return QStringLiteral("SIGQUIT");
    case 4:
        return QStringLiteral("SIGILL");
    case 5:
        return QStringLiteral("SIGTRAP");
    case 6:
        return QStringLiteral("SIGABRT");
    case 7:
        return QStringLiteral("SIGBUS");
    case 8:
        return QStringLiteral("SIGFPE");
    case 9:
        return QStringLiteral("SIGKILL");
    case 10:
        return QStringLiteral("SIGUSR1");
    case 11:
        return QStringLiteral("SIGSEGV");
    case 12:
        return QStringLiteral("SIGUSR2");
    case 13:
        return QStringLiteral("SIGPIPE");
    case 14:
        return QStringLiteral("SIGALRM");
    case 15:
        return QStringLiteral("SIGTERM");
    case 17:
        return QStringLiteral("SIGCHLD");
    case 18:
        return QStringLiteral("SIGCONT");
    case 19:
        return QStringLiteral("SIGSTOP");
    case 20:
        return QStringLiteral("SIGTSTP");
    case 21:
        return QStringLiteral("SIGTTIN");
    case 22:
        return QStringLiteral("SIGTTOU");
    case 23:
        return QStringLiteral("SIGURG");
    case 24:
        return QStringLiteral("SIGXCPU");
    case 25:
        return QStringLiteral("SIGXFSZ");
    case 26:
        return QStringLiteral("SIGVTALRM");
    case 27:
        return QStringLiteral("SIGPROF");
    case 28:
        return QStringLiteral("SIGWINCH");
    case 29:
        return QStringLiteral("SIGIO");
    case 30:
        return QStringLiteral("SIGPWR");
    case 31:
        return QStringLiteral("SIGSYS");
    default:
        return QStringLiteral("信号 %1").arg(signal);
    }
}

QString describeStopReply(const StopReply &reply)
{
    switch (reply.kind) {
    case StopKind::Stopped: {
        QString text = QStringLiteral("已暂停：%1（信号 %2）")
                           .arg(signalName(reply.signal), twoDigitHex(static_cast<quint8>(reply.signal)));
        if (!reply.threadId().isEmpty()) {
            text += QStringLiteral("，线程 %1").arg(reply.threadId());
        }
        return text;
    }
    case StopKind::Exited:
        return QStringLiteral("目标已退出，退出码 %1").arg(reply.signal);
    case StopKind::Terminated:
        return QStringLiteral("目标已终止，信号 %1").arg(reply.signal);
    }
    return QStringLiteral("未知停止原因");
}

// ---- Cortex-M registers --------------------------------------------------------

QString cortexMRegisterName(int index)
{
    static const char *const names[CortexMRegisterCount] = {
        "r0", "r1", "r2",  "r3",  "r4",  "r5", "r6", "r7", "r8",
        "r9", "r10", "r11", "r12", "sp", "lr", "pc", "xpsr",
    };
    if (index < 0 || index >= CortexMRegisterCount) {
        return QStringLiteral("r%1").arg(index);
    }
    return QString::fromLatin1(names[index]);
}

std::optional<quint32> RegisterSet::value(const QString &name) const
{
    for (const RegisterValue &entry : registers) {
        if (entry.name == name) {
            return entry.value;
        }
    }
    return std::nullopt;
}

RegisterSet parseRegisterReply(const QByteArray &payload)
{
    if (payload.startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteMessage(payload));
    }
    if (payload.isEmpty()) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("寄存器回复是空的"));
    }
    for (char byte : payload) {
        if (!isHexDigit(byte)) {
            throw DebugError(DebugErrorKind::Protocol,
                             QStringLiteral("寄存器回复不是十六进制"));
        }
    }
    const int fullWords = payload.size() / 8;
    if (fullWords < 1) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("寄存器回复只有 %1 个十六进制数字，不足一个 32 位寄存器")
                             .arg(payload.size()));
    }
    const int count = std::min(fullWords, CortexMRegisterCount);
    RegisterSet set;
    set.registers.reserve(count);
    for (int index = 0; index < count; ++index) {
        const QByteArray word = QByteArray::fromHex(payload.mid(index * 8, 8));
        const auto *bytes = reinterpret_cast<const unsigned char *>(word.constData());
        const quint32 value = static_cast<quint32>(bytes[0])
            | (static_cast<quint32>(bytes[1]) << 8)
            | (static_cast<quint32>(bytes[2]) << 16)
            | (static_cast<quint32>(bytes[3]) << 24);
        set.registers.append(RegisterValue{cortexMRegisterName(index), value});
    }
    return set;
}

// ---- memory --------------------------------------------------------------------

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
        throw DebugError(DebugErrorKind::Remote, remoteMessage(payload));
    }
    if (payload.isEmpty()) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("读内存的回复是空的（服务器可能不支持 m 命令或地址无效）"));
    }
    if (payload.size() % 2 != 0) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("读内存的十六进制回复长度是奇数：%1").arg(payload.size()));
    }
    for (char byte : payload) {
        if (!isHexDigit(byte)) {
            throw DebugError(DebugErrorKind::Protocol,
                             QStringLiteral("读内存的回复不是十六进制"));
        }
    }
    return fromHex(payload);
}

QString formatHexDump(quint64 base, const QByteArray &data, int bytesPerLine)
{
    if (bytesPerLine < 1) {
        bytesPerLine = 16;
    }
    const int lastIndex = data.isEmpty() ? 0 : static_cast<int>(data.size()) - 1;
    const quint64 last = base + static_cast<quint64>(lastIndex);
    const int width = last > 0xFFFFFFFFULL ? 16 : 8;
    QString out;
    for (int offset = 0; offset < data.size(); offset += bytesPerLine) {
        const int count = std::min(bytesPerLine, static_cast<int>(data.size()) - offset);
        QString hex;
        QString ascii;
        for (int index = 0; index < bytesPerLine; ++index) {
            if (index < count) {
                const auto byte = static_cast<unsigned char>(data.at(offset + index));
                hex += QStringLiteral("%1 ").arg(byte, 2, 16, QLatin1Char('0')).toUpper();
                ascii += (byte >= 0x20 && byte <= 0x7E) ? QChar(byte) : QLatin1Char('.');
            } else {
                hex += QStringLiteral("   ");
                ascii += QLatin1Char(' ');
            }
        }
        out += QStringLiteral("%1  %2 %3\n")
                   .arg(formatAddress(base + static_cast<quint64>(offset), width), hex, ascii);
    }
    if (!out.isEmpty()) {
        out.chop(1);
    }
    return out;
}

std::optional<quint64> parseAddressText(const QString &text)
{
    const QString stripped = text.trimmed();
    if (stripped.isEmpty()) {
        return std::nullopt;
    }
    if (stripped.startsWith(QLatin1Char('-')) || stripped.startsWith(QLatin1Char('+'))) {
        return std::nullopt;
    }
    bool ok = false;
    quint64 value = 0;
    if (stripped.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        value = stripped.mid(2).toULongLong(&ok, 16);
    } else {
        value = stripped.toULongLong(&ok, 10);
    }
    if (!ok) {
        return std::nullopt;
    }
    return value;
}

std::optional<QByteArray> parseHexBytes(const QString &text, QString *error)
{
    QString digits;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch.isSpace() || ch == QLatin1Char(',') || ch == QLatin1Char(';')
            || ch == QLatin1Char(':') || ch == QLatin1Char('-')) {
            continue;
        }
        if (ch == QLatin1Char('0') && i + 1 < text.size()
            && (text.at(i + 1) == QLatin1Char('x') || text.at(i + 1) == QLatin1Char('X'))) {
            ++i;
            continue;
        }
        const bool hex = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
            || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
            || (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
        if (!hex) {
            if (error != nullptr) {
                *error = QStringLiteral("不是十六进制字符：'%1'").arg(ch);
            }
            return std::nullopt;
        }
        digits.append(ch);
    }
    if (digits.isEmpty()) {
        return QByteArray();
    }
    if (digits.size() % 2 != 0) {
        if (error != nullptr) {
            *error = QStringLiteral("十六进制数据必须是偶数个数字（收到 %1 个）").arg(digits.size());
        }
        return std::nullopt;
    }
    return QByteArray::fromHex(digits.toLatin1());
}

// ---- commands ------------------------------------------------------------------

QByteArray breakpointCommand(BreakpointType type, quint64 address, int size, bool insert)
{
    if (size < 1) {
        throw std::invalid_argument("breakpoint size must be >= 1");
    }
    const int kind = type == BreakpointType::Hardware ? 1 : 0;
    return QByteArray(insert ? "Z" : "z") + QByteArray::number(kind) + QByteArray(",")
        + QByteArray::number(address, 16) + QByteArray(",") + QByteArray::number(size);
}

QByteArray monitorCommand(const QString &command)
{
    return QByteArray("qRcmd,") + command.toUtf8().toHex();
}

QByteArray stopReasonCommand()
{
    return QByteArray("?");
}

QByteArray readRegistersCommand()
{
    return QByteArray("g");
}

QByteArray continueCommand()
{
    return QByteArray("vCont;c");
}

QByteArray continueLegacyCommand()
{
    return QByteArray("c");
}

QByteArray stepCommand()
{
    return QByteArray("vCont;s");
}

QByteArray stepLegacyCommand()
{
    return QByteArray("s");
}

QByteArray haltCommand()
{
    return QByteArray("vCont;t");
}

QByteArray resetCommand()
{
    return QByteArray("R00");
}

QByteArray detachCommand()
{
    return QByteArray("D");
}

QByteArray supportedCommand()
{
    return QByteArray("qSupported:multipacket+;vContSupported+");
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

} // namespace egt::debug
