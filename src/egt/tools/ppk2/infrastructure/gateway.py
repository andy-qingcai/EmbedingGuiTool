"""Real/mock-agnostic PPK2 gateway: one device, bytes and command frames only.

Ported from the verified ``ppk2_mcp`` ``PPK2Device`` onto the EGT ports: the
same discovery-by-probing, the same session state, but every failure is a
:class:`~egt.tools.ppk2.application.ports.GatewayError` with an explicit kind
and the gateway never touches pyserial or numpy directly - it works on the
neutral :class:`~egt.tools.ppk2.application.ports.SerialBytePort`, so the
identical code runs on real hardware (``PySerialPortFactory``) and on the
byte-level mock (``MockPortFactory``).

The gateway does NOT interpret sample words: ``read_stream`` moves bytes,
decoding/conversion is the application layer's job (ingest/process/display
separation). The 0x20 RESET frame is never sent (it re-enumerates USB,
``docs/NOTES.md`` §1).
"""

from __future__ import annotations

import logging
import os
from collections.abc import Callable

from egt.shared.clock import Clock, SystemClock
from egt.tools.ppk2.application.ports import (
    GatewayError,
    GatewayErrorKind,
    SerialBytePort,
    SerialPortFactory,
)
from egt.tools.ppk2.domain.model import (
    CalibrationTable,
    DeviceIdentity,
    InvalidSessionState,
    MeasurementMode,
    SourceVoltage,
)
from egt.tools.ppk2.domain.protocol import (
    cmd_get_metadata,
    cmd_set_dut_power,
    cmd_set_mode,
    cmd_set_resistor_range,
    cmd_set_source_voltage,
    cmd_spike_filtering,
    cmd_start,
    cmd_stop,
    parse_metadata,
)
from egt.tools.ppk2.infrastructure.pyserial_ports import (
    candidate_ports,
    classify_serial_error,
)

_LOG = logging.getLogger(__name__)

#: Read timeout used while probing a candidate port during discovery.
DISCOVER_OPEN_TIMEOUT_S = 0.3
#: Total budget for one port's 0x19 probe answer during discovery.
DISCOVER_PROBE_BUDGET_S = 0.6
#: Read chunk size for the bounded metadata / stream reads.
_CHUNK = 256

_NS_PER_S = 1_000_000_000


def _deadline_ns(clock: Clock, seconds: float) -> int:
    return clock.monotonic_ns() + int(max(0.0, seconds) * _NS_PER_S)


class Ppk2Gateway:
    """Implements :class:`~egt.tools.ppk2.application.ports.ProbeGateway`.

    One instance = one serial session. After :meth:`open` every method belongs
    to the probe worker thread only (single-owner port, ADR-0003).
    """

    def __init__(
        self,
        factory: SerialPortFactory,
        *,
        port_timeout: float = 0.2,
        candidates: Callable[[], list[str]] | None = None,
        clock: Clock | None = None,
        metadata_timeout: float = 3.0,
        probe_budget: float = DISCOVER_PROBE_BUDGET_S,
    ) -> None:
        self._factory = factory
        self._port_timeout = port_timeout
        self._candidates = candidates or candidate_ports
        self._clock: Clock = clock if clock is not None else SystemClock()
        self._metadata_timeout = metadata_timeout
        self._probe_budget = probe_budget
        self._port: SerialBytePort | None = None
        self._port_name: str = "session"
        self._identity: DeviceIdentity | None = None
        self._calibration = CalibrationTable()
        self._mode: MeasurementMode | None = None
        self._vdd_mv: int | None = None
        self._streaming = False

    # ------------------------------------------------------- connection

    def discover(self) -> list[str]:
        """Probe every candidate port with 0x19; answering ports are command ports.

        A port that cannot be opened or stays silent is skipped (the second
        usbmodem port of a real PPK2 never answers - that is normal). An
        enumeration failure of the candidate provider itself is an IO error.

        The port of a live session is reported without being probed: probing
        means open + flush + 0x19, which into an open session pushes a command
        on a running stream and, where the platform allows the second open at
        all, tears the session down.
        """
        try:
            names = list(self._candidates())
        except GatewayError:
            raise
        except Exception as exc:  # noqa: BLE001 - any enumeration break is IO
            raise GatewayError(
                GatewayErrorKind.IO, f"枚举候选串口失败：{exc}", cause=exc
            ) from exc
        found: list[str] = []
        for name in names:
            if self._is_session_port(name):
                found.append(name)
                continue
            try:
                probe = self._factory(name, DISCOVER_OPEN_TIMEOUT_S)
            except (GatewayError, OSError, ValueError) as exc:
                _LOG.info("发现：跳过候选口 %s（无法打开：%s）", name, exc)
                continue
            try:
                if self._probe_answers(probe):
                    found.append(name)
            except (GatewayError, OSError) as exc:
                _LOG.info("发现：候选口 %s 探测失败，跳过（%s）", name, exc)
            finally:
                self._close_quietly(probe, name)
        return found

    def open(self, port: str) -> None:
        """Open the port and read the metadata (identity + calibration)."""
        if self._port is not None:
            self.close()
        try:
            device = self._factory(port, self._port_timeout)
        except (OSError, ValueError) as exc:
            raise self._open_error(port, exc) from exc
        try:
            identity, calibration = self._read_metadata(device, port)
        except GatewayError:
            self._close_quietly(device, port)
            raise
        except OSError as exc:
            self._close_quietly(device, port)
            raise self._io_error(port, "读取元数据", exc) from exc
        self._port = device
        self._port_name = port
        self._identity = identity
        self._calibration = calibration
        self._mode = None
        self._vdd_mv = None
        self._streaming = False

    def close(self) -> None:
        """End the session. Never sends RESET (it would re-enumerate USB)."""
        if self._streaming and self._port is not None:
            try:
                self.stop_stream()
            except (GatewayError, OSError) as exc:
                _LOG.warning("关闭前停止采样失败（忽略）：%s", exc)
        port, self._port = self._port, None
        self._port_name = "session"
        self._identity = None
        self._calibration = CalibrationTable()
        self._mode = None
        self._vdd_mv = None
        self._streaming = False
        if port is not None:
            self._close_quietly(port, "session")

    @property
    def is_connected(self) -> bool:
        return self._port is not None and self._identity is not None

    @property
    def identity(self) -> DeviceIdentity | None:
        return self._identity

    @property
    def calibration(self) -> CalibrationTable:
        return self._calibration

    # ----------------------------------------------------------- commands

    def set_mode(self, mode: MeasurementMode) -> None:
        port = self._require_port("切换模式")
        if self._streaming:
            raise InvalidSessionState("采样进行中，禁止切换模式：先 stop_stream")
        self._write(port, cmd_set_mode(mode), "切换模式")
        self._mode = mode

    def set_source_voltage(self, voltage: SourceVoltage) -> None:
        port = self._require_port("设置输出电压")
        self._write(port, cmd_set_source_voltage(voltage), "设置输出电压")
        self._vdd_mv = voltage.millivolts

    def set_dut_power(self, on: bool) -> None:
        port = self._require_port("设置 DUT 电源")
        self._write(port, cmd_set_dut_power(on), "设置 DUT 电源")

    def set_resistor_range(self, rng: int | None) -> None:
        """Lock range 0-4; ``None`` returns to auto ranging.

        The firmware has no explicit "auto" command: the current mode is
        re-issued instead (verified behaviour, ``docs/NOTES.md`` §8).
        """
        port = self._require_port("设置量程")
        if rng is None:
            if self._mode is None:
                raise InvalidSessionState("未知当前模式，无法恢复自动量程：先 set_mode")
            self._write(port, cmd_set_mode(self._mode), "恢复自动量程")
            return
        self._write(port, cmd_set_resistor_range(rng), "设置量程")

    def set_spike_filtering(self, on: bool) -> None:
        port = self._require_port("设置尖峰滤波")
        self._write(port, cmd_spike_filtering(on), "设置尖峰滤波")

    # ------------------------------------------------------------ stream

    def start_stream(self) -> None:
        port = self._require_port("开始采样")
        try:
            port.reset_input_buffer()
        except OSError as exc:
            raise self._io_error(self._port_name, "清空输入缓冲", exc) from exc
        self._write(port, cmd_start(), "开始采样")
        self._streaming = True

    def stop_stream(self) -> None:
        port = self._require_port("停止采样")
        self._write(port, cmd_stop(), "停止采样")
        self._streaming = False
        deadline = _deadline_ns(self._clock, 0.2)  # drain bytes already in transit
        while self._clock.monotonic_ns() < deadline:
            try:
                waiting = port.in_waiting
            except OSError as exc:
                raise self._io_error(self._port_name, "排空输入缓冲", exc) from exc
            if not waiting:
                break
            try:
                port.read(waiting)
            except OSError as exc:
                raise self._io_error(self._port_name, "排空输入缓冲", exc) from exc

    def read_stream(self, max_bytes: int, timeout: float) -> bytes:
        """Up to ``max_bytes`` of raw stream within ``timeout`` seconds.

        ``b""`` means nothing arrived (bounded poll, not an error). The bytes
        are NOT interpreted here: parsing/conversion belongs to the app layer.
        """
        port = self._require_port("读取采样流")
        want = max(0, int(max_bytes))
        deadline = _deadline_ns(self._clock, timeout)
        out = bytearray()
        while len(out) < want:
            try:
                waiting = port.in_waiting
            except OSError as exc:
                raise self._io_error(self._port_name, "读取采样流", exc) from exc
            if not waiting and self._clock.monotonic_ns() >= deadline:
                break
            size = min(waiting or _CHUNK, want - len(out))
            try:
                chunk = port.read(size)
            except OSError as exc:
                raise self._io_error(self._port_name, "读取采样流", exc) from exc
            if chunk:
                out += chunk
        return bytes(out)

    # --------------------------------------------------------- internals

    def _is_session_port(self, name: str) -> bool:
        """Whether ``name`` names the port this gateway holds open."""
        return (
            self._port is not None
            and os.path.normcase(name) == os.path.normcase(self._port_name)
        )

    def _require_port(self, action: str) -> SerialBytePort:
        if self._port is None:
            raise InvalidSessionState(f"{action}失败：设备未连接，先调用 open(port)")
        return self._port

    def _write(self, port: SerialBytePort, data: bytes, action: str) -> None:
        try:
            port.write(data)
        except OSError as exc:
            raise self._io_error(self._port_name, action, exc) from exc

    def _probe_answers(self, probe: SerialBytePort) -> bool:
        """One 0x19 probe: does ASCII metadata ending with ``END`` arrive?"""
        probe.reset_input_buffer()
        probe.write(cmd_get_metadata())
        deadline = _deadline_ns(self._clock, self._probe_budget)
        buf = bytearray()
        while self._clock.monotonic_ns() < deadline:
            chunk = probe.read(_CHUNK)
            if chunk:
                buf += chunk
                if b"END" in buf:
                    return True
        return False

    def _read_metadata(
        self, port: SerialBytePort, port_name: str
    ) -> tuple[DeviceIdentity, CalibrationTable]:
        port.reset_input_buffer()
        port.write(cmd_get_metadata())
        deadline = _deadline_ns(self._clock, self._metadata_timeout)
        buf = bytearray()
        while True:
            chunk = port.read(_CHUNK)
            if chunk:
                buf += chunk
                if b"END" in buf:
                    return parse_metadata(bytes(buf).decode("utf-8", "replace"))
            if self._clock.monotonic_ns() >= deadline:
                raise GatewayError(
                    GatewayErrorKind.TIMEOUT,
                    f"读取元数据超时：端口 {port_name} 未给出以 END 结尾的应答"
                    "（可能不是 PPK2 命令口）",
                )

    def _open_error(self, port: str, exc: Exception) -> GatewayError:
        kind = classify_serial_error(exc)
        return GatewayError(
            GatewayErrorKind.OPEN_FAILED if kind is GatewayErrorKind.IO else kind,
            f"打开串口 {port} 失败：{exc}",
            cause=exc,
        )

    def _io_error(self, port: str, action: str, exc: OSError) -> GatewayError:
        kind = classify_serial_error(exc)
        text = (
            f"{action}失败（{port}）：设备已断开：{exc}"
            if kind is GatewayErrorKind.DEVICE_LOST
            else f"{action}失败（{port}）：{exc}"
        )
        return GatewayError(kind, text, cause=exc)

    @staticmethod
    def _close_quietly(port: SerialBytePort, name: str) -> None:
        try:
            port.close()
        except OSError as exc:  # the caller is on the shutdown path already
            _LOG.warning("关闭串口 %s 失败（忽略）：%s", name, exc)
