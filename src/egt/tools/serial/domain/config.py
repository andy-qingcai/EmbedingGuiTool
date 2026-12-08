"""Serial configuration value object.

``SerialConfig`` is always valid: normalisation and validation happen at
construction, so a ``SerialConfig`` instance can be passed around freely. It
describes *what* to open in transport-neutral terms; mapping onto pyserial
constants happens in the infrastructure layer.
"""

from __future__ import annotations

import codecs
import os
import re
from dataclasses import dataclass
from enum import Enum

from egt.tools.serial.domain.errors import ConfigError


class Parity(str, Enum):
    """Parity scheme; values are the conventional one-letter symbols."""

    NONE = "N"
    EVEN = "E"
    ODD = "O"
    MARK = "M"
    SPACE = "S"


class FlowControl(str, Enum):
    NONE = "none"
    XON_XOFF = "xon_xoff"
    RTS_CTS = "rts_cts"
    DSR_DTR = "dsr_dtr"


BYTESIZES = (5, 6, 7, 8)
STOPBITS_CHOICES = (1.0, 1.5, 2.0)
BAUDRATE_PRESETS = (9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 2_000_000)
DEFAULT_ENCODINGS = ("utf-8", "ascii", "gbk", "gb18030", "latin-1")

MAX_BAUDRATE = 20_000_000
DEFAULT_LABEL = None

_SCHEME = re.compile(r"^([A-Za-z][A-Za-z0-9+.-]*)://")


def _parse_parity(value: object) -> Parity:
    """Accept the symbol (``"N"``), the name (``"even"``) or a Parity, in any case."""
    if isinstance(value, Parity):
        return value
    text = str(value).strip()
    for candidate in (text.upper(), text.lower()):
        if candidate in Parity.__members__:
            return Parity[candidate]
    if text.upper() in {member.value for member in Parity}:
        return Parity(text.upper())
    raise ConfigError(f"parity {value!r} is not supported")


def _parse_flow_control(value: object) -> FlowControl:
    """Accept the enum, its value, or a human form such as ``"RTS-CTS"``."""
    if isinstance(value, FlowControl):
        return value
    text = str(value).strip().lower().replace("-", "_").replace(" ", "_")
    if text in FlowControl.__members__:
        return FlowControl[text]
    if text in {member.value for member in FlowControl}:
        return FlowControl(text)
    raise ConfigError(f"flow control {value!r} is not supported")


@dataclass(frozen=True, slots=True)
class SerialConfig:
    """How to open one serial endpoint, plus the text encoding used to decode it.

    ``endpoint`` is either a device name (``COM3``, ``/dev/cu.usbserial-1420``) or a
    URL handled by a transport backend (``loop://``, ``pair://lab#a``, ``sim://sensor``,
    ``socket://127.0.0.1:9000``). ``read_timeout`` is the ingestion poll interval;
    ``write_timeout`` bounds a blocked write (flow control stalled).
    """

    endpoint: str
    baudrate: int = 115200
    bytesize: int = 8
    parity: Parity = Parity.NONE
    stopbits: float = 1.0
    flow_control: FlowControl = FlowControl.NONE
    encoding: str = "utf-8"
    label: str | None = None
    read_timeout: float = 0.05
    write_timeout: float = 5.0

    def __post_init__(self) -> None:
        endpoint = str(self.endpoint).strip()
        if not endpoint:
            raise ConfigError("endpoint must not be empty")
        object.__setattr__(self, "endpoint", endpoint)

        if isinstance(self.baudrate, bool) or not isinstance(self.baudrate, int):
            raise ConfigError(f"baudrate must be an integer, got {self.baudrate!r}")
        if not 0 < self.baudrate <= MAX_BAUDRATE:
            raise ConfigError(f"baudrate {self.baudrate} out of range 1..{MAX_BAUDRATE}")

        if self.bytesize not in BYTESIZES:
            raise ConfigError(f"bytesize must be one of {BYTESIZES}, got {self.bytesize!r}")

        object.__setattr__(self, "parity", _parse_parity(self.parity))
        object.__setattr__(self, "flow_control", _parse_flow_control(self.flow_control))

        try:
            stopbits = float(self.stopbits)
        except (TypeError, ValueError) as exc:
            raise ConfigError(f"stopbits {self.stopbits!r} is not a number") from exc
        if stopbits not in STOPBITS_CHOICES:
            raise ConfigError(f"stopbits must be one of {STOPBITS_CHOICES}, got {self.stopbits!r}")
        object.__setattr__(self, "stopbits", stopbits)

        encoding = str(self.encoding).strip().lower()
        try:
            codecs.lookup(encoding)
        except (LookupError, TypeError) as exc:
            raise ConfigError(f"encoding {encoding!r} is not a known Python codec") from exc
        # Keep the user's spelling ("latin-1", not its canonical "iso8859-1"): UI
        # combo boxes compare against it.
        object.__setattr__(self, "encoding", encoding)

        label = None if self.label is None else str(self.label).strip()
        object.__setattr__(self, "label", label or None)

        for name in ("read_timeout", "write_timeout"):
            value = getattr(self, name)
            if not isinstance(value, (int, float)) or isinstance(value, bool) or value <= 0:
                raise ConfigError(f"{name} must be a positive number, got {value!r}")

    @property
    def scheme(self) -> str | None:
        """URL scheme of the endpoint (``"loop"`` for ``loop://``), ``None`` for device names."""
        match = _SCHEME.match(self.endpoint)
        return match.group(1).lower() if match else None

    @property
    def is_virtual(self) -> bool:
        """True for URL endpoints. Virtual endpoints may be opened by several sessions."""
        return self.scheme is not None

    @property
    def endpoint_key(self) -> str:
        """Identity used for the "one session per endpoint" rule (case-insensitive on Windows)."""
        return self.endpoint if self.is_virtual else os.path.normcase(self.endpoint)

    @property
    def display_name(self) -> str:
        """Human-readable session name: the label when set, else the endpoint."""
        return self.label or self.endpoint

    def describe(self) -> str:
        """Line parameters in the usual notation, e.g. ``115200 8N1``."""
        stop = f"{self.stopbits:g}"
        return f"{self.baudrate} {self.bytesize}{self.parity.value}{stop}"
