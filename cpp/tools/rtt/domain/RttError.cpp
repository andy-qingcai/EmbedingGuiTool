#include "domain/RttError.h"

namespace egt::rtt {

RttError::RttError(RttErrorKind kind, QString message)
    : m_kind(kind), m_message(std::move(message)), m_utf8(m_message.toUtf8())
{
}

const char *RttError::what() const noexcept
{
    return m_utf8.constData();
}

RttErrorKind RttError::kind() const noexcept
{
    return m_kind;
}

const QString &RttError::message() const noexcept
{
    return m_message;
}

QString errorKindName(RttErrorKind kind)
{
    switch (kind) {
    case RttErrorKind::Generic:
        return QStringLiteral("generic");
    case RttErrorKind::Layout:
        return QStringLiteral("layout");
    case RttErrorKind::Buffer:
        return QStringLiteral("buffer");
    case RttErrorKind::Memory:
        return QStringLiteral("memory");
    case RttErrorKind::State:
        return QStringLiteral("state");
    case RttErrorKind::NotConnected:
        return QStringLiteral("not-connected");
    case RttErrorKind::NotScanned:
        return QStringLiteral("not-scanned");
    case RttErrorKind::Channel:
        return QStringLiteral("channel");
    case RttErrorKind::Connection:
        return QStringLiteral("connection");
    case RttErrorKind::Rsp:
        return QStringLiteral("rsp");
    case RttErrorKind::RspChecksum:
        return QStringLiteral("rsp-checksum");
    case RttErrorKind::RspProtocol:
        return QStringLiteral("rsp-protocol");
    case RttErrorKind::RspTimeout:
        return QStringLiteral("rsp-timeout");
    case RttErrorKind::RspConnection:
        return QStringLiteral("rsp-connection");
    case RttErrorKind::RspRemote:
        return QStringLiteral("rsp-remote");
    }
    return QStringLiteral("unknown");
}

} // namespace egt::rtt
