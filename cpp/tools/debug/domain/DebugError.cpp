#include "domain/DebugError.h"

namespace egt::debug {

DebugError::DebugError(DebugErrorKind kind, QString message)
    : m_kind(kind), m_message(std::move(message)), m_utf8(m_message.toUtf8())
{
}

const char *DebugError::what() const noexcept
{
    return m_utf8.constData();
}

DebugErrorKind DebugError::kind() const noexcept
{
    return m_kind;
}

const QString &DebugError::message() const noexcept
{
    return m_message;
}

QString errorKindName(DebugErrorKind kind)
{
    switch (kind) {
    case DebugErrorKind::Generic:
        return QStringLiteral("generic");
    case DebugErrorKind::Connection:
        return QStringLiteral("connection");
    case DebugErrorKind::Timeout:
        return QStringLiteral("timeout");
    case DebugErrorKind::Protocol:
        return QStringLiteral("protocol");
    case DebugErrorKind::Checksum:
        return QStringLiteral("checksum");
    case DebugErrorKind::Remote:
        return QStringLiteral("remote");
    case DebugErrorKind::NotConnected:
        return QStringLiteral("not-connected");
    case DebugErrorKind::InvalidArgument:
        return QStringLiteral("invalid-argument");
    case DebugErrorKind::Unsupported:
        return QStringLiteral("unsupported");
    }
    return QStringLiteral("unknown");
}

} // namespace egt::debug
