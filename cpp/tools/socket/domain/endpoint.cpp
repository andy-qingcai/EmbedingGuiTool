#include "tools/socket/domain/endpoint.h"

#include "tools/socket/domain/errors.h"

#include <QChar>
#include <QStringList>

#include <algorithm>

namespace egt::socket {
namespace {

constexpr int kMinPort = 1;
constexpr int kMaxPort = 65'535;

/// True when `text` is exactly four dot-separated decimal octets in 0..255.
bool isIpv4Literal(const QString &text)
{
    const QStringList parts = text.split(QLatin1Char('.'));
    if (parts.size() != 4) {
        return false;
    }
    for (const QString &part : parts) {
        if (part.isEmpty() || part.size() > 3) {
            return false;
        }
        bool ok = false;
        const int value = part.toInt(&ok);
        if (!ok || value < 0 || value > 255) {
            return false;
        }
        // Reject a leading zero ("001"), which Python's ipaddress refuses too.
        if (part.size() > 1 && part.startsWith(QLatin1Char('0'))) {
            return false;
        }
    }
    return true;
}

bool isIpv6Loopback(const QString &host)
{
    const QString lower = host.toLower();
    if (lower == QStringLiteral("::1")) {
        return true;
    }
    // The fully expanded form: 0:0:0:0:0:0:0:1.
    const QStringList parts = lower.split(QLatin1Char(':'));
    if (parts.size() != 8) {
        return false;
    }
    for (int index = 0; index < 7; ++index) {
        if (parts.at(index) != QStringLiteral("0")) {
            return false;
        }
    }
    return parts.at(7) == QStringLiteral("1");
}

} // namespace

Endpoint::Endpoint(QString host, int port) : m_host(std::move(host)), m_port(port)
{
    if (m_host.trimmed().isEmpty()) {
        throw EndpointError("地址不能为空");
    }
    const bool hasWhitespace =
        std::any_of(m_host.cbegin(), m_host.cend(), [](QChar character) { return character.isSpace(); });
    if (m_host != m_host.trimmed() || hasWhitespace) {
        throw EndpointError("地址不能包含空白字符");
    }
    if (m_port < kMinPort || m_port > kMaxPort) {
        throw EndpointError(
            QStringLiteral("端口必须在 %1–%2 之间，收到 %3").arg(kMinPort).arg(kMaxPort).arg(m_port)
                .toStdString());
    }
}

bool Endpoint::isLoopback() const
{
    const QString lower = m_host.toLower();
    if (lower == QStringLiteral("localhost") || lower.endsWith(QStringLiteral(".localhost"))) {
        return true;
    }
    if (isIpv4Literal(lower)) {
        const int firstOctet = lower.section(QLatin1Char('.'), 0, 0).toInt();
        return firstOctet == 127;
    }
    return isIpv6Loopback(lower);
}

bool Endpoint::isIpv6Literal() const
{
    return m_host.contains(QLatin1Char(':'));
}

QString Endpoint::toString() const
{
    if (isIpv6Literal()) {
        return QStringLiteral("[%1]:%2").arg(m_host).arg(m_port);
    }
    return QStringLiteral("%1:%2").arg(m_host).arg(m_port);
}

} // namespace egt::socket
