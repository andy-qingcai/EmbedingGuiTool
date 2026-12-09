"""Plot wiring tests: the plot context as the composition root builds it.

Real service, real adapters, real simulated endpoints and real files - no
hardware (nothing here opens a device port) and no Qt. The whole path is
driven: ingest (serial session / file) -> process (worker) -> store ->
``read_rows``.
"""

from __future__ import annotations

import time
from collections.abc import Callable
from math import isfinite
from pathlib import Path

import pytest

from egt.app.bootstrap import PLOT_TOOL_ID, AppServices, build_services
from egt.tools.plot.application.dtos import PlotSnapshot, SourceKind
from egt.tools.plot.application.facade import READ_CHUNK_ROWS, PlotApi
from egt.tools.plot.application.facade import SERVICE_KEY as PLOT_SERVICE_KEY
from egt.tools.plot.application.ports import SourceError
from egt.tools.plot.domain.errors import ParserSpecError, SourceNotFoundError
from egt.tools.plot.domain.spec import ParseKind, ParserSpec
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.session import SessionState

SETTLE_S = 3.0  # every wait below settles in well under this
SENSOR = "sim://sensor"
BINARY = "sim://binary"
BINARY_SPEC = ParserSpec.binary(
    frame_header_hex="AA 55", frame_length=13, field_format="BB8sB", field_names="len seq xor"
)


def wait_until(predicate: Callable[[], bool], timeout_s: float = SETTLE_S) -> bool:
    """Poll ``predicate`` until true or until the deadline (short sleeps, bounded wait)."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(0.01)
    return predicate()


@pytest.fixture()
def services(tmp_path: Path) -> AppServices:
    built = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    yield built
    built.shutdown()


def open_session(services: AppServices, endpoint: str, **options) -> str:
    session_id = services.serial_api.open_session(SerialConfig(endpoint=endpoint), **options)
    assert wait_until(
        lambda: (
            (s := services.serial_api.session(session_id)) is not None
            and s.state is SessionState.OPEN
        )
    ), f"{endpoint} did not open"
    return session_id


def series_names(snapshot) -> tuple[str, ...]:  # noqa: ANN001 - test helper
    return tuple(stats.name for stats in snapshot.series)


def load_file(services: AppServices, path: Path, **options) -> PlotSnapshot:
    """``load_file`` and wait for *this* load to have run - started and ended.

    ``loading`` is False before the worker picks the request up as well, and
    with a file already loaded the source is a file from the start: so the
    snapshot must be a newer one that shows the file and is not loading.
    """
    api = services.plot_api
    before = api.snapshot().revision
    api.load_file(str(path), **options)
    loaded = wait_until(
        lambda: (
            (s := api.snapshot()).revision > before
            and s.source is not None
            and s.source.kind is SourceKind.FILE
            and not s.loading
        )
    )
    assert loaded, f"{path.name} was not loaded"
    return api.snapshot()


def values_of(snapshot: PlotSnapshot, services: AppServices) -> dict[str, list[float]]:
    batch = services.plot_api.read_rows(0, snapshot.rows)
    assert batch is not None
    return {name: list(column) for name, column in zip(batch.series, batch.values, strict=True)}


class TestWiring:
    def test_the_api_is_published_and_the_tool_is_registered(self, services: AppServices) -> None:
        assert services.services[PLOT_SERVICE_KEY] is services.plot_api
        assert isinstance(services.plot_api, PlotApi)
        ids = {module.descriptor.id for module in services.registry.all()}
        assert {"serial", "ppk2", PLOT_TOOL_ID, "crc"} <= ids

    def test_production_mode_wires_the_same_plot_tool(self, tmp_path: Path) -> None:
        # Builds the real backends; nothing is opened and no port is enumerated.
        services = build_services(mock=False, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
        try:
            assert isinstance(services.plot_api, PlotApi)
            assert services.plot_api.snapshot().sources == ()
        finally:
            services.shutdown()

    def test_nothing_is_read_before_a_source_is_attached(self, services: AppServices) -> None:
        open_session(services, SENSOR)
        assert wait_until(lambda: services.serial_api.sessions()[0].stats.rx_bytes > 0)
        assert services.plot_api.snapshot().rows == 0

    def test_the_attachable_sessions_are_the_open_ones(self, services: AppServices) -> None:
        session_id = open_session(services, SENSOR)
        snapshot = services.plot_api.snapshot()
        assert [source.source_id for source in snapshot.sources] == [session_id]
        assert snapshot.sources[0].is_open
        assert snapshot.sources[0].display_name


class TestSerialSource:
    def test_sensor_lines_become_three_curves(self, services: AppServices) -> None:
        session_id = open_session(services, SENSOR)
        services.plot_api.attach_serial(session_id)
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 4)
        snapshot = services.plot_api.snapshot()
        assert series_names(snapshot) == ("T", "H", "N")
        batch = services.plot_api.read_rows(0, snapshot.rows)
        assert batch is not None and batch.start_index == 0
        values = dict(zip(batch.series, batch.values, strict=True))
        assert all(isfinite(value) and 20 < value < 30 for value in values["T"])
        assert all(isfinite(value) and 55 < value < 65 for value in values["H"])
        counter = [int(value) for value in values["N"]]  # a consecutive run of the sequence counter
        assert counter == list(range(counter[0], counter[0] + len(counter)))
        assert snapshot.source is not None and snapshot.source.source_id == session_id
        assert snapshot.owned is False
        assert snapshot.error is None

    def test_binary_frames_become_curves_once_a_frame_spec_is_set(
        self, services: AppServices
    ) -> None:
        session_id = open_session(services, BINARY)
        services.plot_api.set_parser(BINARY_SPEC)
        services.plot_api.attach_serial(session_id)
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 3)
        snapshot = services.plot_api.snapshot()
        assert series_names(snapshot) == ("len", "seq", "xor")
        batch = services.plot_api.read_rows(0, snapshot.rows)
        assert batch is not None
        values = dict(zip(batch.series, batch.values, strict=True))
        assert set(values["len"]) == {8.0}  # the payload length byte of every frame
        assert snapshot.parse.frames >= 3

    def test_an_unknown_session_is_refused_at_once(self, services: AppServices) -> None:
        with pytest.raises(SourceNotFoundError):
            services.plot_api.attach_serial("no-such-session")
        assert services.plot_api.snapshot().source is None

    def test_a_session_closed_elsewhere_keeps_its_rows_and_says_so(
        self, services: AppServices
    ) -> None:
        session_id = open_session(services, SENSOR)
        services.plot_api.attach_serial(session_id)
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 2)
        services.serial_api.close_session(session_id)
        assert wait_until(
            lambda: (
                (s := services.plot_api.snapshot()).source is not None
                and not s.source.is_open
                and s.error is not None
            )
        )
        snapshot = services.plot_api.snapshot()
        assert snapshot.rows >= 2  # what was received stays readable
        assert services.plot_api.read_rows(0, 2) is not None

    def test_opening_a_port_from_the_plot_goes_through_the_serial_service(
        self, services: AppServices
    ) -> None:
        before = {snapshot.session_id for snapshot in services.serial_api.sessions()}
        source_id = services.plot_api.open_serial(SENSOR, label="bench")
        assert wait_until(
            lambda: any(
                snapshot.session_id == source_id
                and snapshot.state is SessionState.OPEN
                and snapshot.config.label == "bench"
                for snapshot in services.serial_api.sessions()
            )
        )
        assert source_id not in before  # a new session of the serial tool, owned here
        assert wait_until(lambda: services.plot_api.snapshot().owned is True)
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 2)

        services.plot_api.detach()
        assert wait_until(lambda: services.serial_api.session(source_id) is None)
        assert services.plot_api.snapshot().source is None

    def test_the_session_the_plot_opens_records_to_disk(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        # Recording is the serial tool's default for a session, and this one is
        # the serial tool's: closing the pane must not be the end of the bytes.
        source_id = services.plot_api.open_serial(SENSOR, label="bench")
        recording = wait_until(
            lambda: (
                (s := services.serial_api.session(source_id)) is not None
                and s.capture is not None
                and s.stats.rx_bytes >= len("T=25.3,H=61.2,N=1\n")
            )
        )
        assert recording
        capture = services.serial_api.session(source_id).capture
        assert capture is not None
        assert capture.text_path.exists()
        assert capture.text_path.parent.parent == tmp_path / "sessions"

    def test_a_session_that_cannot_record_is_not_opened_at_all(self, tmp_path: Path) -> None:
        # The sessions directory cannot be created (a file is in its place), so
        # the serial service refuses the capture: no session, and the plot says why.
        (tmp_path / "sessions").write_text("in the way", encoding="utf-8")
        services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
        try:
            with pytest.raises(SourceError) as raised:
                services.plot_api.open_serial(SENSOR)
            assert "落盘文件建不出来" in str(raised.value)
            assert services.serial_api.sessions() == []
            assert services.plot_api.snapshot().owned is False
        finally:
            services.shutdown()

    def test_a_file_loaded_over_an_owned_session_closes_that_session(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        source_id = services.plot_api.open_serial(SENSOR, label="mine")
        assert wait_until(
            lambda: (
                services.serial_api.session(source_id) is not None
                and services.plot_api.snapshot().rows >= 1
            )
        )
        path = tmp_path / "trace.csv"
        path.write_text("a\n1\n2\n", encoding="utf-8")
        assert load_file(services, path).rows == 2
        assert wait_until(lambda: services.serial_api.session(source_id) is None)
        assert services.plot_api.snapshot().owned is False

    def test_a_virtual_endpoint_may_be_opened_again_next_to_the_serial_tools_session(
        self, services: AppServices
    ) -> None:
        # Virtual endpoints (``scheme://``) may be held by several sessions, so
        # the plot gets a session of its own next to the serial tool's. A device
        # port held by another session is refused by the serial service
        # (PortInUseError), which the adapter's tests see become a SourceError:
        # no device port can be held offline, so that path is not exercised here.
        other = open_session(services, SENSOR)
        source_id = services.plot_api.open_serial(SENSOR, label="mine")
        assert source_id != other
        assert wait_until(lambda: services.serial_api.session(source_id) is not None)
        assert wait_until(
            lambda: (
                (s := services.serial_api.session(source_id)) is not None
                and s.state is SessionState.OPEN
            )
        )
        assert {info.source_id for info in services.plot_api.snapshot().sources} >= {
            other,
            source_id,
        }  # both are offered for attaching

    def test_shutdown_closes_the_session_the_plot_opened(self, tmp_path: Path) -> None:
        services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
        source_id = services.plot_api.open_serial(SENSOR, label="mine")
        assert wait_until(lambda: services.serial_api.session(source_id) is not None)
        services.plot_api.shutdown()
        assert wait_until(lambda: services.serial_api.session(source_id) is None)
        services.plot_api.shutdown()  # idempotent
        services.shutdown()


class TestFiles:
    def test_a_csv_file_is_loaded_with_its_header(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        path = tmp_path / "trace.csv"
        path.write_text("voltage,current\n1.5,2.5\n1.6,2.6\n1.7,2.7\n", encoding="utf-8")
        snapshot = load_file(services, path)
        assert snapshot.error is None
        assert snapshot.rows == 3
        assert series_names(snapshot) == ("voltage", "current")
        assert snapshot.parse.header_lines == 1
        assert values_of(snapshot, services)["current"] == [2.5, 2.6, 2.7]

    def test_the_last_line_of_a_file_without_a_final_newline_is_kept(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        path = tmp_path / "no-newline.csv"
        path.write_text("a,b\n1,2\n3,4", encoding="utf-8")
        snapshot = load_file(services, path)
        assert snapshot.error is None and snapshot.rows == 2
        assert values_of(snapshot, services)["b"] == [2.0, 4.0]
        # ... and it is still there after the rows were rebuilt from the file's bytes.
        services.plot_api.set_parser(ParserSpec(kind=ParseKind.DELIMITED, delimiter=","))
        assert wait_until(
            lambda: (
                (s := services.plot_api.snapshot()).parser.kind is ParseKind.DELIMITED
                and s.rows == 2
            )
        )

    def test_a_file_in_another_encoding_is_read_with_the_encoding_asked_for(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        path = tmp_path / "gbk.csv"
        path.write_text("电压,电流\n3.3,0.5\n", encoding="gbk")
        snapshot = load_file(services, path, encoding="gbk")
        assert snapshot.error is None and series_names(snapshot) == ("电压", "电流")
        # The same bytes as UTF-8 do not decode: the names come out replaced, not invented.
        other = load_file(services, path)
        assert other.rows == 1 and "电压" not in series_names(other)

    def test_a_capture_log_of_the_serial_tool_opens_as_curves(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        session_id = open_session(services, SENSOR, capture=True)
        assert wait_until(
            lambda: (
                (s := services.serial_api.session(session_id)) is not None
                and s.stats.rx_bytes >= 3 * len("T=25.3,H=61.2,N=1\n")
            )
        )
        snapshot = services.serial_api.session(session_id)
        assert snapshot is not None and snapshot.capture is not None
        log = snapshot.capture.text_path
        assert log.exists() and log.parent.parent == tmp_path / "sessions"
        services.serial_api.close_session(session_id)
        assert wait_until(lambda: services.serial_api.session(session_id) is None)

        plotted = load_file(services, log)
        assert plotted.error is None, plotted.error
        assert series_names(plotted) == ("T", "H", "N")
        assert plotted.rows >= 3
        # Only the ``[time] RX text`` lines are data: the log also holds the
        # tool's own ``SYS`` notices, which are neither a header nor unparsed.
        assert (plotted.parse.lines, plotted.parse.header_lines) == (plotted.rows, 0)
        assert plotted.parse.unparsed == 0
        batch = services.plot_api.read_rows(0, plotted.rows)
        assert batch is not None and all(timestamp > 0 for timestamp in batch.timestamps)

    def test_an_empty_file_is_reported(self, services: AppServices, tmp_path: Path) -> None:
        path = tmp_path / "empty.csv"
        path.write_text("", encoding="utf-8")
        snapshot = load_file(services, path)
        assert snapshot.error is not None and "空" in snapshot.error
        assert snapshot.rows == 0

    def test_a_missing_file_is_reported_through_the_snapshot(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        services.plot_api.load_file(str(tmp_path / "missing.csv"))
        assert wait_until(lambda: services.plot_api.snapshot().error is not None)
        assert "不存在" in services.plot_api.snapshot().error
        assert services.plot_api.snapshot().loading is False

    def test_an_oversized_file_is_refused_before_it_is_read(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        path = tmp_path / "huge.csv"
        with path.open("wb") as stream:  # sparse: 40 MB of zeros without writing them
            stream.truncate(40 * 1024 * 1024)
        services.plot_api.load_file(str(path))
        assert wait_until(lambda: services.plot_api.snapshot().error is not None)
        assert "过大" in services.plot_api.snapshot().error
        assert services.plot_api.snapshot().rows == 0

    def test_an_unknown_encoding_is_refused_at_once(self, services: AppServices) -> None:
        with pytest.raises(SourceError) as raised:
            services.plot_api.load_file("x.csv", encoding="no-such-codec")
        assert "编码" in str(raised.value)


class TestProcessing:
    def test_a_new_parser_rebuilds_the_rows_from_what_was_kept(self, services: AppServices) -> None:
        session_id = open_session(services, SENSOR)
        services.plot_api.attach_serial(session_id)
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 3)
        spec = ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<temp>\d+\.\d)")
        services.plot_api.set_parser(spec)
        assert wait_until(
            lambda: (s := services.plot_api.snapshot()).parser == spec and s.rows >= 3
        )
        snapshot = services.plot_api.snapshot()
        assert series_names(snapshot) == ("temp",)  # rebuilt from the retained bytes
        assert snapshot.parse.unparsed == 0

    def test_an_unusable_parser_is_refused_and_the_rows_stay(self, services: AppServices) -> None:
        session_id = open_session(services, SENSOR)
        services.plot_api.attach_serial(session_id)
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 2)
        before = services.plot_api.snapshot()
        with pytest.raises(ParserSpecError):
            services.plot_api.set_parser(ParserSpec(kind=ParseKind.REGEX, pattern="("))
        after = services.plot_api.snapshot()
        assert after.parser == before.parser and after.rows >= before.rows

    def test_clear_forgets_the_rows_and_keeps_the_source(self, services: AppServices) -> None:
        session_id = open_session(services, SENSOR)
        services.plot_api.attach_serial(session_id)
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 2)
        services.plot_api.clear()
        assert wait_until(
            lambda: (
                (s := services.plot_api.snapshot()).rows == 0
                and s.source is not None
                and s.source.source_id == session_id
            )
        )
        assert services.plot_api.read_rows(0, 10) is None
        assert wait_until(lambda: services.plot_api.snapshot().rows >= 1)  # and goes on

    def test_read_rows_clips_to_what_exists_and_caps_one_chunk(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        path = tmp_path / "many.csv"
        path.write_text("a\n" + "".join(f"{index}\n" for index in range(1000)), encoding="utf-8")
        assert load_file(services, path).rows == 1000
        first = services.plot_api.read_rows(-50, 1)  # clipped to row 0
        assert first is not None and first.start_index == 0 and len(first) == 1
        assert services.plot_api.read_rows(1000, 2000) is None  # nothing retained there
        whole = services.plot_api.read_rows(0, 10**6)
        assert whole is not None and len(whole) == 1000
        head = services.plot_api.read_rows(0, READ_CHUNK_ROWS + 5)
        assert head is not None and len(head) == 1000  # fewer rows than the cap

    def test_detach_keeps_the_rows_readable(self, services: AppServices, tmp_path: Path) -> None:
        path = tmp_path / "three.csv"
        path.write_text("a,b\n1,2\n3,4\n", encoding="utf-8")
        assert load_file(services, path).rows == 2
        services.plot_api.detach()
        assert wait_until(lambda: services.plot_api.snapshot().source is None)
        assert services.plot_api.snapshot().rows == 2
        assert services.plot_api.read_rows(0, 2) is not None
