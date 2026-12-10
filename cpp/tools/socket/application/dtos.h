#pragma once

#include "tools/socket/domain/endpoint.h"
#include "tools/socket/domain/errors.h"
#include "tools/socket/domain/formatting.h"
#include "tools/socket/domain/message.h"
#include "tools/socket/domain/message_buffer.h"
#include "tools/socket/domain/mode.h"
#include "tools/socket/domain/state.h"

#include <QString>

#include <optional>

namespace egt::socket {

/// Published state of one session: lifecycle, endpoint, counters, last error.
///
/// `peer`/`error` are optional so "no peer" and "empty text" stay distinct.
struct NetSnapshot {
    quint64 revision = 0;
    NetState state = NetState::Idle;
    std::optional<NetMode> mode;
    std::optional<Endpoint> endpoint;
    std::optional<QString> peer;
    std::optional<QString> error;
    quint64 rxBytes = 0;
    quint64 txBytes = 0;
    /// Accepted clients (TCP server; 1 for a connected client, 0 otherwise).
    int clients = 0;

    bool isActive() const { return netStateIsActive(state); }
    bool canSend() const { return netStateCanSend(state); }
};

} // namespace egt::socket
