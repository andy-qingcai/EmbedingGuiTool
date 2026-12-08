"""Port enumeration adapter: pyserial's ``list_ports`` -> neutral ``PortInfo``."""

from __future__ import annotations

from collections.abc import Callable, Sequence

from serial.tools import list_ports
from serial.tools.list_ports_common import ListPortInfo

from egt.tools.serial.application.dtos import PortInfo, PortKind
from egt.tools.serial.application.ports import PortScanError


def to_port_info(info: ListPortInfo) -> PortInfo:
    """Pure mapping from a pyserial ``ListPortInfo`` to the neutral DTO.

    Fields are reported as-is (including macOS's ``"n/a"`` description
    placeholder - ``PortInfo.display_name`` drops it for display). Everything
    comports() lists is hardware from this adapter's point of view.
    """
    return PortInfo(
        device=info.device,
        description=info.description or "",
        hwid=info.hwid or "",
        vid=info.vid,
        pid=info.pid,
        serial_number=info.serial_number,
        manufacturer=info.manufacturer,
        location=info.location,
        kind=PortKind.HARDWARE,
    )


#: Zero-argument callable returning whatever comports() would (injectable for tests).
EnumerateFn = Callable[[], Sequence[ListPortInfo]]


class PySerialPortScanner:
    """Lists hardware endpoints through ``serial.tools.list_ports.comports()``."""

    def __init__(self, enumerate_fn: EnumerateFn | None = None) -> None:
        self._enumerate: EnumerateFn = (
            enumerate_fn if enumerate_fn is not None else list_ports.comports
        )

    def list_ports(self) -> list[PortInfo]:
        """Every endpoint the OS currently exposes, sorted by device name.

        Raises :class:`PortScanError` when the OS enumeration itself fails;
        an empty result is a normal (reported) outcome, not an error.
        """
        try:
            infos = list(self._enumerate())
        except Exception as exc:  # noqa: BLE001 - any backend failure is a scan failure
            raise PortScanError(f"枚举串口端口失败：{exc}") from exc
        mapped = [to_port_info(info) for info in infos]
        mapped.sort(key=lambda port: port.device)
        return mapped
