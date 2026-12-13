#pragma once

#include "application/DebugPorts.h"
#include "infrastructure/GdbSocket.h"
#include "infrastructure/RspClient.h"

#include <QMap>
#include <QString>

#include <memory>

namespace egt::debug {

struct GdbSessionOptions {
    int connectTimeoutMs = 3000;
    int requestTimeoutMs = 2000;
    /// How long vCont;c waits for an immediate stop before reporting "running".
    int continueAckMs = 300;
    /// How long the 0x03 interrupt waits for the stop reply.
    int interruptTimeoutMs = 2000;
    int maxRetries = 3;
    /// Largest memory block per m/M packet; qSupported PacketSize lowers it.
    int chunkSize = 512;
};

/// A GDB Server session over one QTcpSocket. All calls are blocking and must
/// run on the debug-worker thread.
class GdbDebugSession final : public DebugSessionPort {
public:
    ~GdbDebugSession() override;

    static std::unique_ptr<GdbDebugSession> open(const QString &host, int port,
                                                 GdbSessionOptions options = {});

    StopReply queryStop() override;
    RegisterSet readRegisters() override;

    QByteArray readMemory(quint64 address, int length) override;
    void writeMemory(quint64 address, const QByteArray &data) override;

    void setBreakpoint(bool hardware, quint64 address, int size) override;
    void clearBreakpoint(bool hardware, quint64 address, int size) override;

    ContinueOutcome resume() override;
    StopReply halt() override;
    StopReply step() override;

    QString reset() override;
    QString monitor(const QString &command) override;

    void close() override;

private:
    GdbDebugSession(std::unique_ptr<GdbSocket> socket, GdbSessionOptions options);

    void requireOpen() const;
    int chunkBytes() const;
    QString monitorInternal(const QString &command);
    static void requireOk(const QByteArray &reply, const QString &what);

    std::unique_ptr<GdbSocket> m_socket;
    std::unique_ptr<RspClient> m_client;
    GdbSessionOptions m_options;
    QMap<QString, QString> m_features;
    int m_chunkBytes = 512;
    bool m_closed = false;
};

/// Production factory: a new socket per ``open``; no automatic reconnection.
class GdbDebugSessionFactory final : public DebugSessionFactory {
public:
    explicit GdbDebugSessionFactory(GdbSessionOptions options = {});

    std::unique_ptr<DebugSessionPort> open(const QString &host, int port) override;

private:
    GdbSessionOptions m_options;
};

} // namespace egt::debug
