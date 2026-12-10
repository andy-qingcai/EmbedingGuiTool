#pragma once

#include "application/RttPorts.h"
#include "domain/GdbRsp.h"

#include <QByteArray>
#include <QString>

#include <memory>

class QTcpSocket;

namespace egt::rtt {

/// One connected TCP socket to a GDB Server, presenting the ``RttTransport``
/// protocol. The tool connects to a server the user already runs; it never
/// claims the USB/J-Link probe itself.
class GdbSocketTransport : public RttTransport {
public:
    ~GdbSocketTransport() override;

    /// Connect; a refusal is a Chinese, typed error.
    static std::unique_ptr<GdbSocketTransport> connectTo(const QString &host,
                                                         quint16 port,
                                                         int connectTimeoutMs = 3000);

    void write(const QByteArray &data) override;
    QByteArray read(int size, int timeoutMs) override;
    void close() override;

    bool closed() const;

private:
    explicit GdbSocketTransport(std::unique_ptr<QTcpSocket> socket);

    std::unique_ptr<QTcpSocket> m_socket;
    bool m_closed = false;
};

/// One GDB Server connection; ``readMemory``/``writeMemory`` are RSP requests.
/// The RTT control block is located and parsed by the application/domain
/// layers, not here. No reconnection happens by itself.
class GdbRttSession : public RttSessionPort {
public:
    ~GdbRttSession() override;

    static std::unique_ptr<GdbRttSession> open(const QString &host,
                                               quint16 port,
                                               int connectTimeoutMs = 3000,
                                               int timeoutMs = 2000,
                                               int chunkSize = 1024);

    QByteArray readMemory(quint64 address, int length) override;
    void writeMemory(quint64 address, const QByteArray &data) override;
    void close() override;

    bool closed() const;
    GdbRspClient &client();

private:
    GdbRttSession(std::unique_ptr<GdbSocketTransport> transport, GdbRspOptions options);
    void requireOpen() const;

    std::unique_ptr<GdbSocketTransport> m_transport;
    std::unique_ptr<GdbRspClient> m_client;
    bool m_closed = false;
};

/// Production factory: a new socket per ``open``; no automatic reconnection.
class GdbRttSessionFactory : public RttSessionFactory {
public:
    explicit GdbRttSessionFactory(int connectTimeoutMs = 3000,
                                  int timeoutMs = 2000,
                                  int chunkSize = 1024);

    std::unique_ptr<RttSessionPort> open(const QString &host, quint16 port) override;

private:
    int m_connectTimeoutMs;
    int m_timeoutMs;
    int m_chunkSize;
};

} // namespace egt::rtt
