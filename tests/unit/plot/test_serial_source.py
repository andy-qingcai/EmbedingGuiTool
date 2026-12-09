"""``SerialFacadeSource`` against a fake of the serial tool's api.

No real port is ever opened or enumerated: the fake (``tests/support``) records
what the adapter asked the serial service to do, and the real serial value
objects (``SessionSnapshot``, ``StreamRecord``) drive the listener callbacks,
which in production arrive on the session worker threads.
"""

from __future__ import annotations

import threading

import pytest

from egt.tools.plot.application import messages
from egt.tools.plot.application.dtos import RawChunk, SourceInfo, SourceKind, SourcePort
from egt.tools.plot.application.ports import SourceError
from egt.tools.plot.infrastructure.serial_source import SerialFacadeSource
from egt.tools.serial.application.dtos import PortInfo, SessionErrorInfo, SessionErrorKind
from egt.tools.serial.application.ports import CaptureError, PortScanError
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import ConfigError, PortInUseError, SessionNotFoundError
from egt.tools.serial.domain.session import SessionState, SessionStatsSnapshot
from egt.tools.serial.domain.stream import Direction, FramingMode, RecordKind
from tests.support.fake_serial_api import DEFAULT_ENDPOINT as ENDPOINT
from tests.support.fake_serial_api import DEFAULT_SESSION_ID as SESSION_ID
from tests.support.fake_serial_api import FakeSerialApi
from tests.support.fake_serial_api import make_record as record
from tests.support.fake_serial_api import make_snapshot as snapshot


class RecordingListener:
    """Plot-side listener that records every delivery."""

    def __init__(self) -> None:
        self.chunk_calls: list[list[RawChunk]] = []
        self.changed: list[SourceInfo] = []

    def on_chunks(self, chunks: list[RawChunk]) -> None:
        self.chunk_calls.append(list(chunks))

    def on_source_changed(self, info: SourceInfo) -> None:
        self.changed.append(info)


@pytest.fixture()
def api() -> FakeSerialApi:
    return FakeSerialApi()


@pytest.fixture()
def source(api: FakeSerialApi) -> SerialFacadeSource:
    return SerialFacadeSource(api)


class TestSessions:
    def test_opening_and_open_are_offered_in_creation_order(self, api, source) -> None:
        api.snapshots = [
            snapshot(session_id="s-open", state=SessionState.OPEN),
            snapshot(session_id="s-opening", state=SessionState.OPENING),
            snapshot(session_id="s-error", state=SessionState.ERROR),
            snapshot(session_id="s-closing", state=SessionState.CLOSING),
        ]
        infos = source.sessions()
        assert [info.source_id for info in infos] == ["s-open", "s-opening"]
        assert all(info.kind is SourceKind.SERIAL for info in infos)
        assert all(info.is_open for info in infos)

    def test_display_name_and_encoding_come_from_the_snapshot(self, api, source) -> None:
        api.snapshots = [
            snapshot(config=SerialConfig(endpoint=ENDPOINT, label="板子"), encoding="gbk")
        ]
        (info,) = source.sessions()
        assert info.display_name == "板子"
        assert info.encoding == "gbk"

    def test_an_empty_service_offers_nothing(self, api, source) -> None:
        assert source.sessions() == []

    @pytest.mark.parametrize(
        ("framing", "line_framed"),
        [(FramingMode.LINE, True), (FramingMode.CHUNK, False)],
        ids=["line", "chunk"],
    )
    def test_whether_whole_lines_arrive_is_part_of_the_offered_session(
        self, api, source, framing, line_framed
    ) -> None:
        # The plot cannot know if its first bytes are the tail of a line unless
        # the session's framing says so.
        api.snapshots = [snapshot(framing=framing)]
        assert source.sessions()[0].line_framed is line_framed


class TestListPorts:
    def test_ports_are_mapped_to_device_and_description(self, api, source) -> None:
        api.ports = [
            PortInfo(ENDPOINT, "USB Serial"),
            PortInfo("/dev/cu.usbmodem1", "n/a"),
        ]
        assert source.list_ports() == [
            SourcePort(device=ENDPOINT, description="USB Serial"),
            SourcePort(device="/dev/cu.usbmodem1", description="n/a"),
        ]

    def test_a_scan_failure_becomes_a_source_error(self, api, source) -> None:
        api.scan_error = PortScanError("扫描炸了")
        with pytest.raises(SourceError) as raised:
            source.list_ports()
        assert str(raised.value) == messages.port_scan_failed("扫描炸了")
        assert isinstance(raised.value.__cause__, PortScanError)


class TestBusy:
    def test_is_endpoint_busy_delegates(self, api, source) -> None:
        api.busy = {ENDPOINT}
        assert source.is_endpoint_busy(ENDPOINT) is True
        assert source.is_endpoint_busy("/dev/other") is False


class TestOpen:
    def test_open_builds_a_config_and_returns_the_session_id(self, api, source) -> None:
        assert source.open(ENDPOINT, baudrate=9600, label="板子") == SESSION_ID
        (config,) = api.open_calls
        assert isinstance(config, SerialConfig)
        assert (config.endpoint, config.baudrate, config.label) == (ENDPOINT, 9600, "板子")

    def test_the_session_records_to_disk_like_every_serial_session(self, api, source) -> None:
        # The serial tool's sessions record by default; one opened here is no
        # different, or the bytes would be gone with the pane.
        source.open(ENDPOINT)
        assert api.open_capture == [True]

    def test_open_defaults(self, api, source) -> None:
        source.open(ENDPOINT)
        (config,) = api.open_calls
        assert (config.baudrate, config.label) == (115200, None)

    def test_open_a_virtual_endpoint_like_any_device_name(self, api, source) -> None:
        source.open("sim://sensor")
        (config,) = api.open_calls
        assert config.endpoint == "sim://sensor"

    @pytest.mark.parametrize("baudrate", [0, -1, 20_000_001])
    def test_a_bad_baudrate_is_rejected_before_the_service_is_asked(
        self, api, source, baudrate
    ) -> None:
        with pytest.raises(SourceError) as raised:
            source.open(ENDPOINT, baudrate=baudrate)
        assert ENDPOINT in str(raised.value)
        assert api.open_calls == []

    def test_an_empty_endpoint_is_rejected_before_the_service_is_asked(self, api, source) -> None:
        with pytest.raises(SourceError) as raised:
            source.open("   ")
        assert "串口地址无效" in str(raised.value)
        assert api.open_calls == []

    @pytest.mark.parametrize("endpoint", [None, 123, ["COM3"]])
    def test_a_non_text_endpoint_never_reaches_the_service(self, api, source, endpoint) -> None:
        # SerialConfig alone would turn these into devices named "None" / "123"
        with pytest.raises(SourceError) as raised:
            source.open(endpoint)  # type: ignore[arg-type]
        assert "地址必须是文本" in str(raised.value)
        assert api.open_calls == []

    def test_a_config_error_keeps_the_original_cause(self, api, source) -> None:
        with pytest.raises(SourceError) as raised:
            source.open("")
        assert isinstance(raised.value.__cause__, ConfigError)

    def test_a_busy_port_becomes_a_source_error(self, api, source) -> None:
        api.open_error = PortInUseError("已被占用")
        with pytest.raises(SourceError) as raised:
            source.open(ENDPOINT)
        assert str(raised.value) == messages.serial_port_busy(ENDPOINT)
        assert len(api.open_calls) == 1  # the service was asked, and said no

    def test_a_capture_that_cannot_start_means_no_session_and_a_source_error(
        self, api, source
    ) -> None:
        # The service creates no session when the capture files cannot be made,
        # so there is nothing to plot from and nothing left to close.
        api.capture_error = CaptureError("落盘目录不可写")
        with pytest.raises(SourceError) as raised:
            source.open(ENDPOINT)
        assert str(raised.value) == messages.serial_capture_unavailable(ENDPOINT, "落盘目录不可写")
        assert isinstance(raised.value.__cause__, CaptureError)
        assert api.snapshots == []  # nothing was announced as open


class TestClose:
    def test_close_delegates_to_the_service(self, api, source) -> None:
        source.close(SESSION_ID)
        assert api.close_calls == [SESSION_ID]

    def test_closing_an_unknown_source_is_ignored(self, api, source) -> None:
        def raise_not_found(session_id: str) -> None:
            api.close_calls.append(session_id)
            raise SessionNotFoundError(session_id)

        api.close_session = raise_not_found  # type: ignore[method-assign]
        source.close("gone")  # must not raise
        assert api.close_calls == ["gone"]


class TestRecordSubscription:
    def test_rx_data_records_become_one_chunk_call(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_records(SESSION_ID, [record(seq=1), record(seq=2, timestamp_ns=2_000)])
        assert len(listener.chunk_calls) == 1
        assert listener.chunk_calls[0] == [
            RawChunk(source_id=SESSION_ID, timestamp_ns=1_000, data=b"12.5 3\n"),
            RawChunk(source_id=SESSION_ID, timestamp_ns=2_000, data=b"12.5 3\n"),
        ]

    def test_tx_notice_and_empty_records_are_filtered(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_records(
            SESSION_ID,
            [
                record(seq=1, direction=Direction.TX),  # sent, not received
                record(seq=2, kind=RecordKind.NOTICE, data=b""),
                record(seq=3, data=b""),  # empty record
                record(seq=4, kind=RecordKind.LINE, data=b"ok\n"),  # a non-notice kind passes
            ],
        )
        assert listener.chunk_calls == [
            [RawChunk(source_id=SESSION_ID, timestamp_ns=1_000, data=b"ok\n")]
        ]

    def test_a_notice_never_passes_even_with_bytes(self, api, source) -> None:
        # Notices are empty by contract; should one carry text, it is a tool
        # message all the same and must not be plotted as data.
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_records(SESSION_ID, [record(seq=1, kind=RecordKind.NOTICE, data=b"closed")])
        assert listener.chunk_calls == []

    def test_nothing_passes_no_callback(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_records(SESSION_ID, [record(direction=Direction.TX), record(data=b"")])
        assert listener.chunk_calls == []
        assert listener.changed == []

    def test_an_unknown_session_id_is_still_forwarded(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_records("someone-else", [record()])
        assert listener.chunk_calls[0][0].source_id == "someone-else"


class TestSessionChanged:
    def test_open_maps_to_an_open_source_without_error(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        snap = snapshot(config=SerialConfig(endpoint=ENDPOINT, label="板子"), encoding="gbk")
        api.emit_session_changed(snap)
        assert listener.changed == [
            SourceInfo(
                source_id=SESSION_ID,
                kind=SourceKind.SERIAL,
                display_name="板子",
                is_open=True,
                encoding="gbk",
                error=None,
            )
        ]

    def test_opening_counts_as_open(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_session_changed(snapshot(state=SessionState.OPENING))
        assert listener.changed[0].is_open is True

    def test_the_framing_travels_with_every_announcement(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_session_changed(snapshot(framing=FramingMode.CHUNK))
        api.emit_session_changed(snapshot(framing=FramingMode.LINE))
        assert [info.line_framed for info in listener.changed] == [False, True]

    @pytest.mark.parametrize(
        ("state", "expected_open"),
        [
            (SessionState.OPEN, True),
            (SessionState.OPENING, True),
            (SessionState.ERROR, False),
            (SessionState.CLOSING, False),
            (SessionState.CLOSED, False),
        ],
    )
    def test_is_open_follows_the_alive_rule(self, api, source, state, expected_open) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_session_changed(snapshot(state=state))
        assert listener.changed[0].is_open is expected_open

    def test_an_open_failure_names_the_endpoint(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_session_changed(
            snapshot(
                state=SessionState.ERROR,
                error=SessionErrorInfo(SessionErrorKind.OPEN_FAILED, "没有那个口", 5),
            )
        )
        (info,) = listener.changed
        assert info.is_open is False
        assert info.error == messages.serial_open_failed(ENDPOINT, "没有那个口")

    @pytest.mark.parametrize(
        "kind",
        [
            SessionErrorKind.READ_FAILED,
            SessionErrorKind.WRITE_FAILED,
            SessionErrorKind.DEVICE_LOST,
            SessionErrorKind.CAPTURE_FAILED,
            SessionErrorKind.INTERNAL,
        ],
    )
    def test_any_other_failure_names_the_session(self, api, source, kind) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_session_changed(
            snapshot(
                config=SerialConfig(endpoint=ENDPOINT, label="板子"),
                state=SessionState.ERROR,
                error=SessionErrorInfo(kind, "线断了", 5),
            )
        )
        assert listener.changed[0].error == messages.source_failed("板子", "线断了")

    def test_a_closed_snapshot_carries_no_error_by_default(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_session_changed(snapshot(state=SessionState.CLOSED))
        assert listener.changed[0].error is None

    def test_every_state_is_forwarded_even_uninteresting_ones(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        for state in SessionState:  # declaration order: CLOSED, OPENING, OPEN, CLOSING, ERROR
            api.emit_session_changed(snapshot(state=state))
        assert [info.is_open for info in listener.changed] == [False, True, True, False, False]


class TestStatsAreIgnored:
    def test_stats_never_reach_the_listener(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)
        api.emit_stats(snapshot(stats=SessionStatsSnapshot(rx_bytes=99)))
        assert listener.chunk_calls == [] and listener.changed == []


class TestUnsubscribe:
    def test_after_unsubscribing_nothing_is_delivered(self, api, source) -> None:
        listener = RecordingListener()
        unsubscribe = source.subscribe(listener)
        unsubscribe()
        api.emit_records(SESSION_ID, [record()])
        api.emit_session_changed(snapshot())
        api.emit_stats(snapshot())
        assert listener.chunk_calls == [] and listener.changed == []

    def test_unsubscribing_twice_is_harmless(self, api, source) -> None:
        unsubscribe = source.subscribe(RecordingListener())
        unsubscribe()
        unsubscribe()  # must not raise

    def test_a_delivery_that_passed_the_check_completes_and_then_nothing_arrives(
        self, api, source
    ) -> None:
        """Unsubscribing during a delivery lets that one finish and stops the rest."""
        entered = threading.Event()
        release = threading.Event()

        class Blocking(RecordingListener):
            def on_chunks(self, chunks: list[RawChunk]) -> None:
                super().on_chunks(chunks)
                entered.set()
                assert release.wait(timeout=5)  # unsubscribed meanwhile, from outside

        listener = Blocking()
        unsubscribe = source.subscribe(listener)
        emitter = threading.Thread(target=api.emit_records, args=(SESSION_ID, [record()]))
        emitter.start()
        try:
            assert entered.wait(timeout=5)
            stopper = threading.Thread(target=unsubscribe)
            stopper.start()
            stopper.join(timeout=5)  # it does not wait for the delivery to end
            assert not stopper.is_alive()
        finally:
            release.set()
            emitter.join(timeout=5)
        assert len(listener.chunk_calls) == 1  # the delivery in flight completed

        api.emit_records(SESSION_ID, [record()])
        api.emit_session_changed(snapshot())
        api.emit_stats(snapshot())
        assert len(listener.chunk_calls) == 1 and listener.changed == []

    def test_a_new_subscription_after_unsubscribing_delivers_again(self, api, source) -> None:
        listener = RecordingListener()
        source.subscribe(listener)()
        source.subscribe(listener)  # the fresh subscription is unaffected
        api.emit_records(SESSION_ID, [record()])
        assert len(listener.chunk_calls) == 1

    def test_a_listener_may_call_back_into_the_adapter_from_another_thread(
        self, api, source
    ) -> None:
        """Re-entrancy during a delivery must not deadlock (no lock is held)."""
        entered = threading.Event()
        answered = threading.Event()
        holder: dict[str, object] = {}

        def on_chunks(chunks: list[RawChunk]) -> None:
            def other_thread() -> None:
                source.sessions()  # a facade call from inside a delivery
                holder["unsubscribe"]()  # ...and an unsubscribe
                answered.set()

            helper = threading.Thread(target=other_thread)
            helper.start()
            entered.set()
            helper.join(timeout=5)

        listener = RecordingListener()
        listener.on_chunks = on_chunks  # type: ignore[method-assign]
        holder["unsubscribe"] = source.subscribe(listener)
        api.emit_records(SESSION_ID, [record()])
        assert entered.wait(timeout=5)
        assert answered.wait(timeout=5)
