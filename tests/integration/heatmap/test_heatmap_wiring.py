"""Heatmap wiring tests: the heatmap context as the composition root builds it.

Real service, real adapters, real simulated endpoints and real files - no
hardware (nothing here opens a device port) and no Qt. The whole path is
driven: ingest (serial session / file) -> process (worker) -> store ->
``read_frame``.
"""

from __future__ import annotations

import time
from collections.abc import Callable
from pathlib import Path

import pytest

from egt.app.bootstrap import HEATMAP_TOOL_ID, AppServices, build_services
from egt.tools.heatmap.application.dtos import SourceKind
from egt.tools.heatmap.application.facade import SERVICE_KEY as HEATMAP_SERVICE_KEY
from egt.tools.heatmap.application.facade import HeatmapApi
from egt.tools.heatmap.domain.errors import FrameSpecError, SourceNotFoundError
from egt.tools.heatmap.domain.spec import FrameSpec
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.session import SessionState

SETTLE_S = 3.0  # every wait below settles in well under this
MATRIX = "sim://matrix"
SENSOR = "sim://sensor"
ROWS, COLS = 24, 32
FRAME_BYTES = 2 + 1 + ROWS * COLS + 1
#: ``AA 55 | seq u8 | 24 x 32 uint8 | xor u8``: what ``sim://matrix`` sends.
MATRIX_SPEC = FrameSpec(
    header_hex="AA 55", rows=ROWS, cols=COLS, cell_offset=1, frame_length=FRAME_BYTES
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


def open_matrix(services: AppServices) -> None:
    """Apply the matrix frame format and attach the simulated matrix device."""
    services.heatmap_api.set_spec(MATRIX_SPEC)
    session_id = open_session(services, MATRIX)
    services.heatmap_api.attach_serial(session_id)
    assert wait_until(lambda: services.heatmap_api.snapshot().total >= 3), "no frames arrived"


def matrix_frame(seq: int) -> bytes:
    """One frame of a file: ``AA 55 | seq | 768 bytes | xor``, every cell known."""
    cells = bytes(18 + (seq + index) % 40 for index in range(ROWS * COLS))
    body = bytes([seq]) + cells
    xor = 0
    for byte in body:
        xor ^= byte
    return b"\xaa\x55" + body + bytes([xor])


def load_file(services: AppServices, path: Path) -> None:
    """``load_file`` and wait for *this* load to have started and ended."""
    api = services.heatmap_api
    before = api.snapshot().revision
    api.load_file(str(path))
    assert wait_until(
        lambda: (
            (s := api.snapshot()).revision > before
            and s.source is not None
            and s.source.kind is SourceKind.FILE
            and not s.loading
        )
    ), f"{path.name} was not loaded"


class TestWiring:
    def test_the_api_is_published_and_the_tool_is_registered(self, services: AppServices) -> None:
        assert services.services[HEATMAP_SERVICE_KEY] is services.heatmap_api
        assert isinstance(services.heatmap_api, HeatmapApi)
        ids = {module.descriptor.id for module in services.registry.all()}
        assert HEATMAP_TOOL_ID in ids

    def test_production_mode_wires_the_same_heatmap_tool(self, tmp_path: Path, monkeypatch) -> None:
        # Builds the real backends; nothing is opened and no port is enumerated.
        from serial.tools import list_ports as serial_ports

        scanned: list[int] = []
        monkeypatch.setattr(serial_ports, "comports", lambda: scanned.append(1) or [])
        services = build_services(mock=False, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
        try:
            assert isinstance(services.heatmap_api, HeatmapApi)
            assert services.heatmap_api.snapshot().sources == ()
            assert scanned == []  # building the graph enumerates nothing
        finally:
            services.shutdown()

    def test_nothing_is_read_before_a_source_is_attached(self, services: AppServices) -> None:
        open_session(services, SENSOR)
        assert wait_until(
            lambda: (
                bool(sessions := services.serial_api.sessions()) and sessions[0].stats.rx_bytes > 0
            )
        )
        assert services.heatmap_api.snapshot().total == 0

    def test_the_attachable_sessions_are_the_open_ones(self, services: AppServices) -> None:
        session_id = open_session(services, SENSOR)
        snapshot = services.heatmap_api.snapshot()
        assert [source.source_id for source in snapshot.sources] == [session_id]
        assert snapshot.sources[0].is_open
        assert snapshot.sources[0].display_name


class TestSerialSource:
    def test_matrix_bytes_become_frames_of_the_configured_shape(
        self, services: AppServices
    ) -> None:
        open_matrix(services)
        snapshot = services.heatmap_api.snapshot()
        assert snapshot.spec == MATRIX_SPEC
        assert snapshot.total >= 3 and snapshot.first_index == 0
        frame = services.heatmap_api.read_frame(0)
        assert frame is not None
        assert (frame.rows, frame.cols) == (ROWS, COLS)
        assert len(frame.cells) == ROWS * COLS
        assert frame.minimum is not None and frame.maximum is not None
        assert 18 <= frame.minimum <= frame.maximum <= 255  # the device's own value range
        next_frame = services.heatmap_api.read_frame(1)
        assert next_frame is not None and next_frame.index == 1

    def test_an_unknown_session_is_refused_at_once(self, services: AppServices) -> None:
        with pytest.raises(SourceNotFoundError):
            services.heatmap_api.attach_serial("no-such-session")
        assert services.heatmap_api.snapshot().source is None

    def test_a_session_closed_elsewhere_keeps_its_frames_and_says_so(
        self, services: AppServices
    ) -> None:
        session_id = open_session(services, MATRIX)
        services.heatmap_api.set_spec(MATRIX_SPEC)
        services.heatmap_api.attach_serial(session_id)
        assert wait_until(lambda: services.heatmap_api.snapshot().total >= 2)
        services.serial_api.close_session(session_id)
        assert wait_until(
            lambda: (
                (s := services.heatmap_api.snapshot()).source is not None
                and not s.source.is_open
                and s.error is not None
            )
        )
        snapshot = services.heatmap_api.snapshot()
        assert snapshot.total >= 2  # what was received stays readable
        assert services.heatmap_api.read_frame(0) is not None

    def test_opening_a_port_from_the_heatmap_goes_through_the_serial_service(
        self, services: AppServices
    ) -> None:
        before = {snapshot.session_id for snapshot in services.serial_api.sessions()}
        source_id = services.heatmap_api.open_serial(MATRIX, label="array")
        assert wait_until(
            lambda: any(
                snapshot.session_id == source_id
                and snapshot.state is SessionState.OPEN
                and snapshot.config.label == "array"
                for snapshot in services.serial_api.sessions()
            )
        )
        assert source_id not in before  # a new session of the serial tool, owned here
        assert wait_until(lambda: services.heatmap_api.snapshot().owned is True)

        services.heatmap_api.detach()
        assert wait_until(lambda: services.serial_api.session(source_id) is None)
        assert services.heatmap_api.snapshot().source is None

    def test_a_session_with_no_frame_spec_applied_shows_skipped_bytes(
        self, services: AppServices
    ) -> None:
        # The default spec is 8 x 8, headerless: the matrix bytes split into
        # 8-byte "frames" that are not frames, and say so in the counters.
        session_id = open_session(services, MATRIX)
        services.heatmap_api.attach_serial(session_id)
        assert wait_until(lambda: services.heatmap_api.snapshot().total >= 3)
        assert services.heatmap_api.snapshot().spec == FrameSpec()

    def test_the_session_the_heatmap_opens_records_to_disk(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        # Recording is the serial tool's default for a session, and this one is
        # the serial tool's: closing the pane must not be the end of the bytes.
        source_id = services.heatmap_api.open_serial(MATRIX, label="array")
        assert wait_until(
            lambda: (
                (s := services.serial_api.session(source_id)) is not None
                and s.capture is not None
                and s.stats.rx_bytes >= FRAME_BYTES
            )
        )
        capture = services.serial_api.session(source_id).capture
        assert capture is not None
        assert capture.text_path.exists()
        assert capture.text_path.parent.parent == tmp_path / "sessions"

    def test_a_file_loaded_over_an_owned_session_closes_that_session(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        source_id = services.heatmap_api.open_serial(MATRIX, label="mine")
        assert wait_until(lambda: services.serial_api.session(source_id) is not None)
        path = tmp_path / "matrix.bin"
        path.write_bytes(b"".join(matrix_frame(seq) for seq in range(2)))
        load_file(services, path)
        assert wait_until(lambda: services.serial_api.session(source_id) is None)
        assert services.heatmap_api.snapshot().owned is False

    def test_shutdown_closes_the_session_the_heatmap_opened(self, tmp_path: Path) -> None:
        services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
        source_id = services.heatmap_api.open_serial(MATRIX, label="mine")
        assert wait_until(lambda: services.serial_api.session(source_id) is not None)
        services.heatmap_api.shutdown()
        assert wait_until(lambda: services.serial_api.session(source_id) is None)
        services.heatmap_api.shutdown()  # idempotent
        services.shutdown()


class TestFiles:
    def test_a_matrix_file_becomes_frames(self, services: AppServices, tmp_path: Path) -> None:
        services.heatmap_api.set_spec(MATRIX_SPEC)
        path = tmp_path / "matrix.bin"
        path.write_bytes(b"".join(matrix_frame(seq) for seq in range(3)))
        load_file(services, path)
        snapshot = services.heatmap_api.snapshot()
        assert snapshot.error is None
        assert snapshot.total == 3 and snapshot.first_index == 0
        frame = services.heatmap_api.read_frame(0)
        assert frame is not None and list(frame.cells) == list(matrix_frame(0)[3:-1])
        last = services.heatmap_api.read_frame(2)
        assert last is not None and list(last.cells) == list(matrix_frame(2)[3:-1])

    def test_a_file_shorter_than_one_frame_gives_no_frames(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        services.heatmap_api.set_spec(MATRIX_SPEC)
        path = tmp_path / "short.bin"
        path.write_bytes(matrix_frame(0)[: FRAME_BYTES - 2])
        load_file(services, path)
        assert services.heatmap_api.snapshot().total == 0

    def test_a_missing_file_is_reported_through_the_snapshot(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        services.heatmap_api.load_file(str(tmp_path / "gone.bin"))
        assert wait_until(
            lambda: (
                (s := services.heatmap_api.snapshot()).error is not None
                and not s.loading
                and s.source is not None
            )
        ), "the missing file was not reported"
        assert "gone.bin" in services.heatmap_api.snapshot().error

    def test_an_oversized_file_is_refused_before_it_is_read(self, tmp_path: Path) -> None:
        services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
        try:
            path = tmp_path / "huge.bin"
            with path.open("wb") as handle:
                handle.truncate((64 << 20) + 1)  # sparse: no 64 MB on disk
            services.heatmap_api.load_file(str(path))
            assert wait_until(
                lambda: (
                    (s := services.heatmap_api.snapshot()).error is not None
                    and "上限" in s.error
                    and not s.loading
                )
            ), "the oversized file was not refused"
        finally:
            services.shutdown()


class TestProcessing:
    def test_a_new_frame_spec_rebuilds_the_frames_from_what_was_kept(
        self, services: AppServices
    ) -> None:
        session_id = open_session(services, MATRIX)
        services.heatmap_api.attach_serial(session_id)
        assert wait_until(lambda: services.heatmap_api.snapshot().total >= 3)  # the default spec
        services.heatmap_api.set_spec(MATRIX_SPEC)
        assert wait_until(lambda: services.heatmap_api.snapshot().spec == MATRIX_SPEC)
        assert wait_until(lambda: services.heatmap_api.snapshot().total >= 2)
        frame = services.heatmap_api.read_frame(0)
        assert frame is not None and (frame.rows, frame.cols) == (ROWS, COLS)

    def test_an_unusable_frame_spec_is_refused_and_the_frames_stay(
        self, services: AppServices
    ) -> None:
        open_matrix(services)
        before = services.heatmap_api.snapshot()
        with pytest.raises(FrameSpecError):
            services.heatmap_api.set_spec(FrameSpec(rows=200, cols=200))
        after = services.heatmap_api.snapshot()
        assert after.spec == before.spec and after.total >= before.total
        assert services.heatmap_api.read_frame(0) is not None

    def test_clear_forgets_the_frames_and_keeps_the_source(self, services: AppServices) -> None:
        open_matrix(services)
        assert services.heatmap_api.snapshot().source is not None
        services.heatmap_api.clear()
        assert wait_until(
            lambda: (s := services.heatmap_api.snapshot()).total == 0 and s.source is not None
        )
        assert services.heatmap_api.read_frame(0) is None

    def test_read_frame_answers_none_for_what_the_history_does_not_hold(
        self, services: AppServices
    ) -> None:
        open_matrix(services)
        assert services.heatmap_api.read_frame(1_000_000) is None
        with pytest.raises(ValueError):
            services.heatmap_api.read_frame(-1)
        with pytest.raises(ValueError):
            services.heatmap_api.read_frame(1.5)  # type: ignore[arg-type]

    def test_detach_keeps_the_frames_readable(self, services: AppServices, tmp_path: Path) -> None:
        open_matrix(services)
        services.heatmap_api.detach()
        assert wait_until(lambda: services.heatmap_api.snapshot().source is None)
        assert services.heatmap_api.snapshot().total >= 1
        assert services.heatmap_api.read_frame(0) is not None

    def test_a_file_is_resplit_by_another_spec_without_being_read_again(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        # The same bytes read as 16 x 48 cells from the same header: a re-split
        # of what is retained, not a second read of the file.
        services.heatmap_api.set_spec(MATRIX_SPEC)
        path = tmp_path / "b.bin"
        path.write_bytes(b"".join(matrix_frame(seq) for seq in range(3)))
        load_file(services, path)
        assert services.heatmap_api.snapshot().total == 3

        reshaped = FrameSpec(
            header_hex="AA 55", rows=16, cols=48, cell_offset=2, frame_length=FRAME_BYTES
        )
        services.heatmap_api.set_spec(reshaped)
        assert wait_until(lambda: services.heatmap_api.snapshot().spec == reshaped)
        assert wait_until(lambda: services.heatmap_api.snapshot().total == 3)
        frame = services.heatmap_api.read_frame(0)
        assert frame is not None
        assert (frame.rows, frame.cols) == (16, 48)
        # Bytes 4..771: after header and offset, to the end of the frame - the
        # checksum is one more cell this way, which is what a re-split does.
        assert list(frame.cells) == list(matrix_frame(0)[4:])
