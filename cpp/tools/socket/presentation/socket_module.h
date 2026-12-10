#pragma once

#include "platform/ToolModule.h"
#include "tools/socket/application/facade.h"

#include <QString>

#include <functional>
#include <memory>
#include <vector>

namespace egt::socket {

class SocketPane;

/// The network debugger tool: one independent connection per pane.
///
/// Each connection owns its own NetApi service, its own socket-worker thread,
/// its own SocketBridge and its own SocketPane. The pane's 新建连接 button asks
/// the module for one more; closing a pane closes only that connection. Merely
/// constructing the module opens nothing and starts no thread.
class SocketToolModule final : public IToolModule {
public:
    using ApiFactory = std::function<std::unique_ptr<NetApi>()>;

    /// One service per connection, built by the caller (the composition root
    /// passes a Qt-backed factory; tests pass fakes). The module itself never
    /// touches infrastructure.
    explicit SocketToolModule(ApiFactory apiFactory);
    ~SocketToolModule() override;

    SocketToolModule(const SocketToolModule &) = delete;
    SocketToolModule &operator=(const SocketToolModule &) = delete;

    QString id() const override;
    QString title() const override;
    QString glyph() const override;

    void activate(IToolHost &host) override;
    void deactivate() override;

    int connectionCount() const;
    SocketPane *pane(const QString &paneId) const;

    /// Add one more independent connection. Called by the pane button; this is
    /// the only way a second socket session ever appears.
    void requestNewConnection();

    /// Close one connection and remove its pane; other connections stay up.
    void closeConnection(const QString &paneId);

private:
    struct Connection;

    void openConnection();
    void teardown(Connection &connection, bool removePane);

    ApiFactory m_apiFactory;
    IToolHost *m_host = nullptr;
    bool m_active = false;
    int m_nextNumber = 1;
    std::vector<std::unique_ptr<Connection>> m_connections;
};

} // namespace egt::socket
