"""Parameterised CRC models and a bitwise reference implementation.

Pure domain layer: no Qt, no I/O. Parameters follow the CRC RevEng catalogue
semantics (Rocksoft^tm model): ``poly``/``init``/``xorout`` are given in the
non-reflected MSB-first form regardless of ``refin``/``refout``. Every
catalogue entry is pinned by its published check value for the ASCII string
``"123456789"`` (asserted in ``tests/unit/plugins/test_crc.py``), so a wrong
parameter cannot slip in unnoticed.
"""

from __future__ import annotations

from dataclasses import dataclass

from egt.shared.errors import EgtError


class UnknownCrcModelError(EgtError):
    """The requested model name is not in :data:`CATALOG`."""


@dataclass(frozen=True, slots=True)
class CrcModel:
    """One CRC algorithm definition (CRC RevEng catalogue semantics).

    ``poly``, ``init`` and ``xorout`` are always expressed in the catalogue's
    non-reflected form; ``refin``/``refout`` only say whether message bytes and
    the final register are reflected.
    """

    name: str
    width: int
    poly: int
    init: int
    refin: bool
    refout: bool
    xorout: int

    def __post_init__(self) -> None:
        if not self.name.strip():
            raise ValueError("CRC model name must not be blank")
        # Byte-oriented bitwise algorithm requires width >= 8; real catalogue
        # models never go below 8 anyway.
        if not 8 <= self.width <= 64:
            raise ValueError(f"{self.name}: width must be 8..64, got {self.width}")
        limit = (1 << self.width) - 1
        for field_name, value in (
            ("poly", self.poly),
            ("init", self.init),
            ("xorout", self.xorout),
        ):
            if not 0 <= value <= limit:
                raise ValueError(
                    f"{self.name}: {field_name} {value:#x} does not fit in {self.width} bits"
                )


# Ordered catalogue shown in the UI dropdown; parameters per the CRC RevEng
# catalogue, each validated by its check value for "123456789".
CATALOG: tuple[CrcModel, ...] = (
    CrcModel(name="CRC-8", width=8, poly=0x07, init=0x00, refin=False, refout=False, xorout=0x00),
    CrcModel(
        name="CRC-8/MAXIM", width=8, poly=0x31, init=0x00, refin=True, refout=True, xorout=0x00
    ),
    CrcModel(
        name="CRC-16/MODBUS",
        width=16,
        poly=0x8005,
        init=0xFFFF,
        refin=True,
        refout=True,
        xorout=0x0000,
    ),
    CrcModel(
        name="CRC-16/CCITT-FALSE",
        width=16,
        poly=0x1021,
        init=0xFFFF,
        refin=False,
        refout=False,
        xorout=0x0000,
    ),
    CrcModel(
        name="CRC-16/XMODEM", width=16, poly=0x1021, init=0x0000, refin=False, refout=False,
        xorout=0x0000,
    ),
    CrcModel(
        name="CRC-16/X25", width=16, poly=0x1021, init=0xFFFF, refin=True, refout=True,
        xorout=0xFFFF,
    ),
    CrcModel(
        name="CRC-32",
        width=32,
        poly=0x04C11DB7,
        init=0xFFFFFFFF,
        refin=True,
        refout=True,
        xorout=0xFFFFFFFF,
    ),
)

_BY_NAME = {model.name: model for model in CATALOG}


def get_model(name: str) -> CrcModel:
    """Look up a catalogue model by exact name.

    :raises UnknownCrcModelError: if ``name`` is not in :data:`CATALOG`.
    """
    try:
        return _BY_NAME[name]
    except KeyError:
        raise UnknownCrcModelError(
            f"unknown CRC model {name!r}; available models: {', '.join(_BY_NAME)}"
        ) from None


def compute(model: CrcModel, data: bytes) -> int:
    """CRC of ``data`` under ``model`` (bitwise, correctness over speed).

    Reflected models (``refin=True``) are computed in the equivalent LSB-first
    mirror register: raw bytes XORed into the low end, right shifts with the
    reflected polynomial, starting from the reflected ``init``. A ``refout``
    of ``False`` on such a model is handled by reflecting the mirror register
    back at the end.
    """
    mask = (1 << model.width) - 1
    if model.refin:
        crc = _reflect(model.init, model.width)
        poly = _reflect(model.poly, model.width)
        for byte in data:
            crc ^= byte
            for _ in range(8):
                crc = (crc >> 1) ^ poly if crc & 1 else crc >> 1
        if not model.refout:
            crc = _reflect(crc, model.width)
    else:
        crc = model.init
        top = 1 << (model.width - 1)
        for byte in data:
            crc ^= byte << (model.width - 8)
            for _ in range(8):
                crc = (crc << 1) ^ model.poly if crc & top else crc << 1
            crc &= mask
        if model.refout:
            crc = _reflect(crc, model.width)
    return (crc ^ model.xorout) & mask


def format_result(value: int, width: int) -> str:
    """Render a CRC value as zero-padded uppercase hex sized by ``width``.

    8 bits -> 2 digits, 16 -> 4, 32 -> 8 (general: ``ceil(width/8)`` bytes).
    """
    if width < 1:
        raise ValueError("width must be positive")
    if value < 0:
        raise ValueError("CRC value must not be negative")
    digits = (width + 7) // 8 * 2
    return f"{value:0{digits}X}"


def _reflect(value: int, width: int) -> int:
    """Mirror ``width`` bits of ``value`` (bit 0 swaps with bit ``width-1``)."""
    result = 0
    for _ in range(width):
        result = (result << 1) | (value & 1)
        value >>= 1
    return result
