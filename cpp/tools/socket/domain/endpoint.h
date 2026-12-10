#pragma once

#include <QString>

namespace egt::socket {

/// A network endpoint (host name or IP literal, port).
///
/// Validation is deliberately synchronous and strict: the value object is the
/// last place a malformed address can be refused before a socket is touched.
/// Construction throws EndpointError with a Chinese message.
class Endpoint {
public:
    Endpoint(QString host, int port);

    const QString &host() const { return m_host; }
    int port() const { return m_port; }

    /// Whether the host is a loopback address (127.0.0.0/8, ::1, localhost).
    bool isLoopback() const;

    /// Whether the host is an IPv6 literal (affects display and socket family).
    bool isIpv6Literal() const;

    /// "host:port"; IPv6 literals are bracketed.
    QString toString() const;

    bool operator==(const Endpoint &other) const
    {
        return m_port == other.m_port && m_host == other.m_host;
    }
    bool operator!=(const Endpoint &other) const { return !(*this == other); }

private:
    QString m_host;
    int m_port;
};

} // namespace egt::socket
