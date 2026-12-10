#pragma once

#include <stdexcept>
#include <string>

namespace egt::socket {

/// Base class of every error raised on purpose in the socket-tool context.
/// Messages are user-facing (the pane shows them), hence Chinese.
class SocketToolError : public std::runtime_error {
public:
    explicit SocketToolError(const std::string &message)
        : std::runtime_error(message)
    {
    }
};

/// A host/port value is invalid.
class EndpointError : public SocketToolError {
public:
    using SocketToolError::SocketToolError;
};

/// A server bind was asked for a non-loopback address; only loopback is allowed.
class LoopbackRequiredError : public EndpointError {
public:
    using EndpointError::EndpointError;
};

/// The request needs a connected socket.
class NotConnectedError : public SocketToolError {
public:
    using SocketToolError::SocketToolError;
};

/// A new connection was asked for while the current one is still active.
class AlreadyActiveError : public SocketToolError {
public:
    using SocketToolError::SocketToolError;
};

/// Hex text cannot be parsed into bytes (invalid character or odd digit count).
class HexFormatError : public SocketToolError {
public:
    using SocketToolError::SocketToolError;
};

} // namespace egt::socket
