"""Domain errors of the serial-tool context (pure Python, no dependencies)."""

from __future__ import annotations

from egt.shared.errors import EgtError


class SerialToolError(EgtError):
    """Base class for every error raised on purpose in the serial-tool context."""


class ConfigError(SerialToolError):
    """A :class:`SerialConfig` value is invalid."""


class HexFormatError(SerialToolError):
    """Hex text cannot be parsed into bytes (odd digit count or invalid characters)."""


class SessionNotFoundError(SerialToolError):
    """No session with this id: unknown, or already closed and removed."""


class SessionNotOpenError(SerialToolError):
    """The operation needs an OPEN session but the session is in another state."""


class PortInUseError(SerialToolError):
    """The endpoint is already owned by another session."""


class InvalidTransitionError(SerialToolError):
    """A session state transition violates the aggregate invariant (a programming error)."""
