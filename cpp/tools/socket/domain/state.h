#pragma once

#include <QString>

namespace egt::socket {

/// Lifecycle of one socket session.
///
/// Idle -> Connecting -> Connected for a client or UDP bind;
/// Idle -> Connecting -> Listening -> Connected -> Listening for a server.
/// A failure returns to Idle with the reason in the snapshot.
enum class NetState {
    Idle,
    Connecting,
    Listening,
    Connected,
};

QString netStateLabel(NetState state);

/// Whether the session currently owns a socket (connecting counts).
bool netStateIsActive(NetState state);

/// Whether a payload can be handed to the socket in this state.
bool netStateCanSend(NetState state);

} // namespace egt::socket
