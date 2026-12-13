#pragma once

#include <QByteArray>
#include <QString>

#include <exception>

namespace egt::debug {

/// Why a debug operation failed. Remote (``E NN``) and InvalidArgument are
/// non-fatal for an open session; Connection / Protocol / Timeout mean the
/// stream can no longer be trusted.
enum class DebugErrorKind {
    Generic,
    Connection,
    Timeout,
    Protocol,
    Checksum,
    Remote,
    NotConnected,
    InvalidArgument,
    Unsupported,
};

/// Base error of the GDB debug context. Messages are user-visible Chinese
/// sentences; identifiers stay English.
class DebugError : public std::exception {
public:
    DebugError(DebugErrorKind kind, QString message);

    const char *what() const noexcept override;
    DebugErrorKind kind() const noexcept;
    const QString &message() const noexcept;

private:
    DebugErrorKind m_kind;
    QString m_message;
    QByteArray m_utf8;
};

/// A readable name for a kind (log lines and test failure messages).
QString errorKindName(DebugErrorKind kind);

} // namespace egt::debug
