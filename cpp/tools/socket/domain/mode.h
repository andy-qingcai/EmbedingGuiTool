#pragma once

#include <QString>

namespace egt::socket {

/// What kind of socket the tool owns.
enum class NetMode {
    TcpClient, ///< dials a remote endpoint
    TcpServer, ///< listens on a local endpoint and accepts clients
    Udp,       ///< binds a local datagram endpoint and replies to the last peer
};

QString netModeLabel(NetMode mode);

/// Text of the pane's primary action button in this mode.
QString netModeActionLabel(NetMode mode);

/// Whether this mode listens/accepts instead of dialing.
bool netModeIsServer(NetMode mode);

/// Whether the local endpoint is bound (server and UDP do; a client dials).
bool netModeBinds(NetMode mode);

} // namespace egt::socket
