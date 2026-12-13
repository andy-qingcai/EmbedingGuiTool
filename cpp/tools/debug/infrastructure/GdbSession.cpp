#include "infrastructure/GdbSession.h"

#include "domain/DebugError.h"
#include "domain/RspCodec.h"

#include <QStringList>

#include <algorithm>
#include <stdexcept>

namespace egt::debug {

namespace {

QString remoteErrorText(const QByteArray &reply)
{
    const QString text = QString::fromUtf8(reply);
    return QStringLiteral("GDB Server 返回错误：%1")
        .arg(text.isEmpty() ? QStringLiteral("(空)") : text);
}

QByteArray shortReply(const QByteArray &reply)
{
    return reply.left(32);
}

} // namespace

GdbDebugSession::GdbDebugSession(std::unique_ptr<GdbSocket> socket, GdbSessionOptions options)
    : m_socket(std::move(socket)), m_options(options)
{
    if (m_options.chunkSize < 1) {
        m_options.chunkSize = 512;
    }
    m_chunkBytes = m_options.chunkSize;
}

GdbDebugSession::~GdbDebugSession()
{
    close();
}

std::unique_ptr<GdbDebugSession> GdbDebugSession::open(const QString &host, int port,
                                                       GdbSessionOptions options)
{
    if (port < 1 || port > 65535) {
        throw DebugError(DebugErrorKind::InvalidArgument,
                         QStringLiteral("GDB Server 端口必须是 1..65535 的整数，收到 %1").arg(port));
    }
    auto socket = GdbSocket::connectTo(host, port, options.connectTimeoutMs);
    auto session = std::unique_ptr<GdbDebugSession>(
        new GdbDebugSession(std::move(socket), options));

    RspOptions rspOptions;
    rspOptions.requestTimeoutMs = options.requestTimeoutMs;
    rspOptions.maxRetries = options.maxRetries;
    session->m_client = std::make_unique<RspClient>(*session->m_socket, rspOptions);

    // qSupported is advisory: a server that ignores it can still serve m/M/g.
    try {
        const std::optional<QByteArray> reply =
            session->m_client->requestOptional(supportedCommand(), 1000);
        if (reply.has_value()) {
            session->m_features = parseSupportedReply(*reply);
        }
    } catch (const DebugError &error) {
        if (error.kind() == DebugErrorKind::Connection
            || error.kind() == DebugErrorKind::Checksum) {
            session->close();
            throw;
        }
        // Timeout / protocol refusal: continue without features.
    }

    int chunk = options.chunkSize;
    const auto packetSize = session->m_features.constFind(QStringLiteral("PacketSize"));
    if (packetSize != session->m_features.constEnd()) {
        bool ok = false;
        const int bytes = packetSize.value().toInt(&ok, 16);
        if (ok && bytes > 32) {
            chunk = std::min(chunk, (bytes - 32) / 2);
        }
    }
    session->m_chunkBytes = std::max(chunk, 1);
    return session;
}

void GdbDebugSession::requireOpen() const
{
    if (m_closed) {
        throw DebugError(DebugErrorKind::Connection,
                         QStringLiteral("GDB Server 会话已关闭"));
    }
}

int GdbDebugSession::chunkBytes() const
{
    return std::max(m_chunkBytes, 1);
}

StopReply GdbDebugSession::queryStop()
{
    requireOpen();
    return parseStopReply(m_client->request(stopReasonCommand()));
}

RegisterSet GdbDebugSession::readRegisters()
{
    requireOpen();
    return parseRegisterReply(m_client->request(readRegistersCommand()));
}

QByteArray GdbDebugSession::readMemory(quint64 address, int length)
{
    requireOpen();
    if (length < 0) {
        throw std::invalid_argument("length must be >= 0");
    }
    if (length == 0) {
        return {};
    }
    if (address > 0xFFFFFFFFFFFFFFFFULL - static_cast<quint64>(length - 1)) {
        throw DebugError(DebugErrorKind::InvalidArgument,
                         QStringLiteral("读取范围越过 64 位地址空间"));
    }
    QByteArray out;
    out.reserve(length);
    while (out.size() < length) {
        const int want = std::min(chunkBytes(), length - static_cast<int>(out.size()));
        const QByteArray reply =
            m_client->request(readMemoryCommand(address + static_cast<quint64>(out.size()), want));
        const QByteArray data = parseMemoryReply(reply);
        if (data.isEmpty()) {
            throw DebugError(DebugErrorKind::Protocol,
                             QStringLiteral("服务器没有返回内存数据（地址 0x%1）")
                                 .arg(QString::number(address + static_cast<quint64>(out.size()), 16)));
        }
        out.append(data.left(want));
        if (data.size() < want) {
            break;
        }
    }
    return out;
}

void GdbDebugSession::writeMemory(quint64 address, const QByteArray &data)
{
    requireOpen();
    if (data.isEmpty()) {
        return;
    }
    if (address > 0xFFFFFFFFFFFFFFFFULL - static_cast<quint64>(data.size() - 1)) {
        throw DebugError(DebugErrorKind::InvalidArgument,
                         QStringLiteral("写入范围越过 64 位地址空间"));
    }
    int offset = 0;
    while (offset < data.size()) {
        const QByteArray block = data.mid(offset, chunkBytes());
        const QByteArray reply = m_client->request(
            writeMemoryCommand(address + static_cast<quint64>(offset), block));
        requireOk(reply, QStringLiteral("写内存"));
        offset += block.size();
    }
}

void GdbDebugSession::setBreakpoint(bool hardware, quint64 address, int size)
{
    requireOpen();
    const BreakpointType type = hardware ? BreakpointType::Hardware : BreakpointType::Software;
    requireOk(m_client->request(breakpointCommand(type, address, size, true)),
              QStringLiteral("设置断点"));
}

void GdbDebugSession::clearBreakpoint(bool hardware, quint64 address, int size)
{
    requireOpen();
    const BreakpointType type = hardware ? BreakpointType::Hardware : BreakpointType::Software;
    requireOk(m_client->request(breakpointCommand(type, address, size, false)),
              QStringLiteral("清除断点"));
}

ContinueOutcome GdbDebugSession::resume()
{
    requireOpen();
    ContinueOutcome outcome;
    std::optional<QByteArray> reply =
        m_client->requestOptional(continueCommand(), m_options.continueAckMs);
    if (reply.has_value() && reply->isEmpty()) {
        // An empty packet means "unsupported": use the legacy continue.
        reply = m_client->requestOptional(continueLegacyCommand(), m_options.continueAckMs);
    }
    if (!reply.has_value() || reply->isEmpty()) {
        // The server accepted the continue and holds its reply until a stop,
        // or the legacy command is also unsupported; either way nothing here
        // proves the target is stopped.
        return outcome;
    }
    if (*reply == "OK") {
        return outcome;
    }
    if (isStopReplyPayload(*reply)) {
        outcome.stopped = true;
        outcome.stop = parseStopReply(*reply);
        return outcome;
    }
    if (reply->startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteErrorText(*reply));
    }
    throw DebugError(DebugErrorKind::Protocol,
                     QStringLiteral("继续运行的回复无法识别：%1")
                         .arg(QString::fromUtf8(shortReply(*reply))));
}

StopReply GdbDebugSession::halt()
{
    requireOpen();
    // The canonical all-stop interrupt: a raw 0x03 outside any packet.
    m_client->writeRaw(QByteArray(1, InterruptByte));
    std::optional<QByteArray> reply = m_client->receiveOptional(m_options.interruptTimeoutMs);
    if (reply.has_value() && isStopReplyPayload(*reply)) {
        return parseStopReply(*reply);
    }
    if (reply.has_value() && reply->startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteErrorText(*reply));
    }

    // Some servers prefer vCont;t; try it when 0x03 produced no stop reply.
    std::optional<QByteArray> alternative =
        m_client->requestOptional(haltCommand(), m_options.requestTimeoutMs);
    if (alternative.has_value() && isStopReplyPayload(*alternative)) {
        return parseStopReply(*alternative);
    }
    if (alternative.has_value() && alternative->startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteErrorText(*alternative));
    }
    return queryStop();
}

StopReply GdbDebugSession::step()
{
    requireOpen();
    std::optional<QByteArray> reply =
        m_client->requestOptional(stepCommand(), m_options.requestTimeoutMs);
    if (!reply.has_value() || reply->isEmpty()) {
        reply = m_client->requestOptional(stepLegacyCommand(), m_options.requestTimeoutMs);
    }
    if (!reply.has_value()) {
        throw DebugError(DebugErrorKind::Timeout,
                         QStringLiteral("单步没有收到停止回复"));
    }
    if (isStopReplyPayload(*reply)) {
        return parseStopReply(*reply);
    }
    if (*reply == "OK") {
        return queryStop();
    }
    if (reply->startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteErrorText(*reply));
    }
    throw DebugError(DebugErrorKind::Protocol,
                     QStringLiteral("单步的回复无法识别：%1")
                         .arg(QString::fromUtf8(shortReply(*reply))));
}

QString GdbDebugSession::reset()
{
    requireOpen();
    QStringList notes;
    bool accepted = false;
    bool halted = false;

    try {
        const std::optional<QByteArray> reply =
            m_client->requestOptional(resetCommand(), 700);
        if (!reply.has_value()) {
            accepted = true;
            notes.append(QStringLiteral("R00 已发送（服务器未回复，按已接受处理）"));
        } else if (reply->isEmpty()) {
            notes.append(QStringLiteral("服务器不支持 R00"));
        } else if (isStopReplyPayload(*reply)) {
            accepted = true;
            halted = true;
            notes.append(describeStopReply(parseStopReply(*reply)));
        } else if (*reply == "OK") {
            accepted = true;
            notes.append(QStringLiteral("R00 复位已接受"));
        } else if (reply->startsWith('E')) {
            notes.append(QStringLiteral("R00 被拒绝：%1").arg(remoteErrorText(*reply)));
        } else {
            accepted = true;
            notes.append(QStringLiteral("R00 回复：%1")
                             .arg(QString::fromUtf8(shortReply(*reply))));
        }
    } catch (const DebugError &error) {
        if (error.kind() == DebugErrorKind::Connection
            || error.kind() == DebugErrorKind::Checksum) {
            throw;
        }
        notes.append(QStringLiteral("R00 失败：%1").arg(error.message()));
    }

    if (!accepted) {
        try {
            const QString output = monitorInternal(QStringLiteral("reset halt"));
            accepted = true;
            halted = true;
            notes.append(QStringLiteral("monitor reset halt 已发送"));
            if (!output.trimmed().isEmpty()) {
                notes.append(output);
            }
        } catch (const DebugError &error) {
            if (error.kind() == DebugErrorKind::Connection
                || error.kind() == DebugErrorKind::Checksum) {
                throw;
            }
            throw DebugError(
                DebugErrorKind::Remote,
                QStringLiteral("复位失败：R00 与 monitor reset halt 都不可用（%1；%2）")
                    .arg(notes.join(QStringLiteral("；")), error.message()));
        }
    }

    if (!halted) {
        try {
            const std::optional<QByteArray> reply =
                m_client->requestOptional(stopReasonCommand(), 700);
            if (reply.has_value() && isStopReplyPayload(*reply)) {
                notes.append(describeStopReply(parseStopReply(*reply)));
            }
        } catch (const DebugError &error) {
            if (error.kind() == DebugErrorKind::Connection
                || error.kind() == DebugErrorKind::Checksum) {
                throw;
            }
        }
    }
    return notes.join(QStringLiteral("；"));
}

QString GdbDebugSession::monitor(const QString &command)
{
    requireOpen();
    if (command.trimmed().isEmpty()) {
        throw DebugError(DebugErrorKind::InvalidArgument,
                         QStringLiteral("monitor 命令不能为空"));
    }
    return monitorInternal(command);
}

QString GdbDebugSession::monitorInternal(const QString &command)
{
    m_client->clearConsole();
    const QByteArray reply = m_client->request(monitorCommand(command));
    if (reply.startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteErrorText(reply));
    }
    if (reply.isEmpty()) {
        throw DebugError(DebugErrorKind::Unsupported,
                         QStringLiteral("GDB Server 不支持 qRcmd（monitor）"));
    }
    QString output = m_client->takeConsole().join(QString());
    if (reply != "OK") {
        if (output.isEmpty()) {
            output = QString::fromUtf8(reply);
        } else {
            output += QString::fromUtf8(reply);
        }
    }
    while (output.endsWith(QLatin1Char('\n')) || output.endsWith(QLatin1Char('\r'))) {
        output.chop(1);
    }
    return output;
}

void GdbDebugSession::close()
{
    if (m_closed) {
        return;
    }
    m_closed = true;
    if (m_socket) {
        m_socket->close();
    }
}

void GdbDebugSession::requireOk(const QByteArray &reply, const QString &what)
{
    if (reply == "OK") {
        return;
    }
    if (reply.startsWith('E')) {
        throw DebugError(DebugErrorKind::Remote, remoteErrorText(reply));
    }
    if (reply.isEmpty()) {
        throw DebugError(DebugErrorKind::Protocol,
                         QStringLiteral("%1：服务器返回了空回复（不支持该命令）").arg(what));
    }
    throw DebugError(DebugErrorKind::Protocol,
                     QStringLiteral("%1 的回复不是 OK：%2")
                         .arg(what, QString::fromUtf8(shortReply(reply))));
}

// ---- factory --------------------------------------------------------------------

GdbDebugSessionFactory::GdbDebugSessionFactory(GdbSessionOptions options)
    : m_options(options)
{
}

std::unique_ptr<DebugSessionPort> GdbDebugSessionFactory::open(const QString &host, int port)
{
    return GdbDebugSession::open(host, port, m_options);
}

} // namespace egt::debug
