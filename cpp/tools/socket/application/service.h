#pragma once

#include "tools/socket/application/facade.h"
#include "tools/socket/application/runtime.h"

#include <mutex>

namespace egt::socket {

/// Application facade implementation: synchronous checks, worker, shutdown.
///
/// `SocketService` validates arguments and preconditions on the caller's
/// thread (throwing a Chinese SocketToolError), posts at most a few commands to
/// the socket-worker and forwards the worker's events unchanged.
///
/// The tool never opens a socket on construction or activation: only
/// `connect`, `listen` and `bind` do, and the pane calls them from a click.
class SocketService final : public NetApi {
public:
    explicit SocketService(TransportFactory transportFactory, int commandCapacity = 32,
                           double pollIntervalSeconds = 0.02);
    ~SocketService() override;

    SocketService(const SocketService &) = delete;
    SocketService &operator=(const SocketService &) = delete;

    void connect(const Endpoint &endpoint) override;
    void listen(const Endpoint &endpoint) override;
    void bind(const Endpoint &endpoint) override;
    void disconnect() override;
    void send(const QByteArray &data) override;

    NetSnapshot snapshot() const override;
    Unsubscribe subscribe(NetListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    void requireRunning() const;

    mutable std::mutex m_lifecycle;
    bool m_shutDown = false;
    SocketRuntime m_runtime;
};

} // namespace egt::socket
