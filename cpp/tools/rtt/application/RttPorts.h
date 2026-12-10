#pragma once

#include <QByteArray>
#include <QString>

#include <memory>

namespace egt::rtt {

/// One open target connection: memory access only, no policy.
class RttSessionPort {
public:
    virtual ~RttSessionPort() = default;

    virtual QByteArray readMemory(quint64 address, int length) = 0;
    virtual void writeMemory(quint64 address, const QByteArray &data) = 0;

    /// Close the connection; idempotent.
    virtual void close() = 0;
};

/// Opens a session to a GDB Server; throws when the server is unreachable.
class RttSessionFactory {
public:
    virtual ~RttSessionFactory() = default;

    virtual std::unique_ptr<RttSessionPort> open(const QString &host, quint16 port) = 0;
};

} // namespace egt::rtt
