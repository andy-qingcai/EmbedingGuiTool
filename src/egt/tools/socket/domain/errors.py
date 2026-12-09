"""Domain errors of the socket-tool context (pure Python, no dependencies)."""

from __future__ import annotations

from egt.shared.errors import EgtError


class SocketToolError(EgtError):
    """Base class for every error raised on purpose in the socket-tool context."""


class EndpointError(SocketToolError):
    """An :class:`~egt.tools.socket.domain.endpoint.Endpoint` value is invalid.

    The messages are user-facing (the pane shows them), hence Chinese.
    """


class LoopbackRequiredError(EndpointError):
    """A server bind was asked for a non-loopback address; only loopback is allowed."""


class NotConnectedError(SocketToolError):
    """The request needs a connected socket."""


class AlreadyActiveError(SocketToolError):
    """A new connection was asked for while another one is active."""


class InvalidTransitionError(SocketToolError):
    """A state transition violates the runtime's invariants (a programming error)."""
