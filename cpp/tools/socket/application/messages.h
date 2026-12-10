#pragma once

#include "tools/socket/domain/endpoint.h"
#include "tools/socket/domain/mode.h"

#include <QString>

#include <optional>

/// User-facing sentences of the socket tool (Chinese; the pane shows them).
namespace egt::socket::messages {

QString endpointRequired();
QString emptyPayload();
QString alreadyActive(const std::optional<NetMode> &mode, const std::optional<Endpoint> &endpoint);
QString notConnected();
QString queueFull(int limit);
QString listenLoopbackOnly(const QString &host);
QString bindLoopbackOnly(const QString &host);
QString connected(const Endpoint &endpoint);
QString listening(const Endpoint &endpoint);
QString bound(const Endpoint &endpoint);
QString disconnected();
QString openFailed(NetMode mode, const Endpoint &endpoint, const QString &reason);
QString acceptFailed(const QString &reason);
QString receiveFailed(const QString &reason);
QString sendFailed(const QString &reason);
QString peerConnected(const QString &peer);
QString peerLeft(const QString &peer);
QString peerLeftWithRemaining(const QString &peer, int remaining);
QString closedByPeer(const QString &peer);
QString serviceClosed();

} // namespace egt::socket::messages
