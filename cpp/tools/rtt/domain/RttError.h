#pragma once

#include <QByteArray>
#include <QString>

#include <exception>

namespace egt::rtt {

/// Why an RTT operation failed. The kinds mirror the Python exception
/// hierarchy one-to-one so a caller that used to catch ``RttMemoryError``
/// still has the same information.
enum class RttErrorKind {
    Generic,
    Layout,
    Buffer,
    Memory,
    State,
    NotConnected,
    NotScanned,
    Channel,
    Connection,
    Rsp,
    RspChecksum,
    RspProtocol,
    RspTimeout,
    RspConnection,
    RspRemote,
};

/// Base error of the RTT context. Messages are user-visible Chinese sentences
/// (the display prints ``message()`` verbatim); identifiers stay English.
class RttError : public std::exception {
public:
    RttError(RttErrorKind kind, QString message);

    const char *what() const noexcept override;
    RttErrorKind kind() const noexcept;
    const QString &message() const noexcept;

private:
    RttErrorKind m_kind;
    QString m_message;
    QByteArray m_utf8;
};

/// A readable name for a kind (log lines and test failure messages).
QString errorKindName(RttErrorKind kind);

} // namespace egt::rtt
