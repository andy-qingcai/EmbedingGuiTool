"""GDB RSP codec and client: framing, escaping, checksums, m/M requests, retries."""

from __future__ import annotations

import pytest

from egt.tools.rtt.domain.errors import (
    RspChecksumError,
    RspConnectionError,
    RspProtocolError,
    RspRemoteError,
    RspTimeoutError,
)
from egt.tools.rtt.domain.gdb_rsp import (
    GdbRspClient,
    checksum,
    decode_packet,
    decode_payload,
    encode_packet,
    escape_payload,
    parse_memory_reply,
    parse_stop_reply,
    parse_supported_reply,
    parse_write_reply,
    read_memory_command,
    write_memory_command,
)
from tests.unit.rtt.fakes import ScriptedTransport, packet


class TestPackets:
    def test_checksum_is_the_byte_sum(self) -> None:
        assert checksum(b"") == 0
        assert checksum(b"abc") == (97 + 98 + 99) & 0xFF

    def test_round_trip(self) -> None:
        payload = b"m20000000,400"
        encoded = encode_packet(payload)
        assert encoded.startswith(b"$") and encoded.endswith(f"#{checksum(payload):02x}".encode())
        decoded, consumed = decode_packet(encoded + b"EXTRA")
        assert decoded == payload
        assert consumed == len(encoded)

    @pytest.mark.parametrize("byte", [b"#", b"$", b"}", b"*"])
    def test_the_four_special_bytes_are_escaped(self, byte: bytes) -> None:
        encoded = escape_payload(b"a" + byte + b"b")
        assert encoded == b"a}" + bytes([byte[0] ^ 0x20]) + b"b"
        assert decode_payload(encoded) == b"a" + byte + b"b"

    def test_run_length_encoding_is_expanded(self) -> None:
        # '*' + '!' repeats the previous byte 33 - 29 == 4 more times.
        assert decode_payload(b"0*!") == b"00000"
        with pytest.raises(RspProtocolError):
            decode_payload(b"*!")
        with pytest.raises(RspProtocolError):
            decode_payload(b"0*")

    def test_a_bad_checksum_is_refused(self) -> None:
        good = encode_packet(b"OK")
        bad = good[:-2] + b"00"
        with pytest.raises(RspChecksumError):
            decode_packet(bad)

    def test_malformed_frames_are_refused(self) -> None:
        for raw in (b"OK#00", b"$OK", b"$OK#0", b"$OK#zz"):
            with pytest.raises(RspProtocolError):
                decode_packet(raw)

    def test_command_builders(self) -> None:
        assert read_memory_command(0x20000000, 0x40) == b"m20000000,40"
        assert write_memory_command(0x10, b"\x00\xff") == b"M10,2:00ff"
        with pytest.raises(ValueError):
            read_memory_command(-1, 4)

    def test_reply_parsers(self) -> None:
        assert parse_memory_reply(b"00ff") == b"\x00\xff"
        with pytest.raises(RspProtocolError):
            parse_memory_reply(b"")
        with pytest.raises(RspProtocolError):
            parse_memory_reply(b"0")
        with pytest.raises(RspProtocolError):
            parse_memory_reply(b"zz")
        with pytest.raises(RspRemoteError):
            parse_memory_reply(b"E01")
        parse_write_reply(b"OK")
        with pytest.raises(RspProtocolError):
            parse_write_reply(b"ok")
        assert parse_supported_reply(b"PacketSize=1000;qXfer:features:read-") == {
            "PacketSize": "1000",
            "qXfer:features:read-": "",
        }
        assert parse_supported_reply(b"E00") == {}
        assert parse_stop_reply(b"T05thread:1;") == "T05thread:1;"
        with pytest.raises(RspRemoteError):
            parse_stop_reply(b"E01")


class TestClient:
    def test_a_request_skips_acks_and_returns_the_payload(self) -> None:
        transport = ScriptedTransport([b"+", packet(b"OK")])
        client = GdbRspClient(transport, timeout_s=0.1)
        assert client.request(b"qSupported") == b"OK"
        assert transport.written[0] == encode_packet(b"qSupported")
        assert transport.written[-1] == b"+"

    def test_a_console_packet_is_kept_and_the_reply_still_arrives(self) -> None:
        output = b"O" + b"hello".hex().encode()
        transport = ScriptedTransport([packet(output), packet(b"OK")])
        client = GdbRspClient(transport, timeout_s=0.1)
        assert client.request(b"m0,1") == b"OK"
        assert client.console == ("hello",)

    def test_a_naked_nak_triggers_a_retransmission(self) -> None:
        transport = ScriptedTransport([b"-", packet(b"OK")])
        client = GdbRspClient(transport, timeout_s=0.1, max_retries=1)
        assert client.request(b"m0,1") == b"OK"
        packet_bytes = encode_packet(b"m0,1")
        assert [sent for sent in transport.written if sent.startswith(b"$")] == [
            packet_bytes,
            packet_bytes,
        ]

    def test_a_bad_checksum_gets_a_nak_and_the_reply_is_read_again(self) -> None:
        bad = packet(b"OK")[:-2] + b"00"
        transport = ScriptedTransport([bad, packet(b"OK")])
        client = GdbRspClient(transport, timeout_s=0.1, max_retries=1)
        assert client.request(b"m0,1") == b"OK"
        assert b"-" in transport.written
        # The request itself went out once: only the reply is retransmitted.
        assert [sent for sent in transport.written if sent.startswith(b"$")] == [
            encode_packet(b"m0,1")
        ]

    def test_retries_are_bounded(self) -> None:
        transport = ScriptedTransport([b"-", b"-", b"-"])
        client = GdbRspClient(transport, timeout_s=0.1, max_retries=1)
        with pytest.raises(RspProtocolError):
            client.request(b"m0,1")

    def test_a_closed_transport_is_a_connection_error(self) -> None:
        client = GdbRspClient(ScriptedTransport([]), timeout_s=0.1)
        with pytest.raises(RspConnectionError):
            client.request(b"m0,1")

    def test_read_memory_is_split_into_chunks(self) -> None:
        transport = ScriptedTransport([packet(b"aabb"), packet(b"ccdd")])
        client = GdbRspClient(transport, timeout_s=0.1)
        assert client.read_memory(0x1000, 4, chunk_size=2) == b"\xaa\xbb\xcc\xdd"
        assert [sent for sent in transport.written if sent.startswith(b"$")] == [
            encode_packet(read_memory_command(0x1000, 2)),
            encode_packet(read_memory_command(0x1002, 2)),
        ]

    def test_a_short_memory_reply_ends_the_read(self) -> None:
        transport = ScriptedTransport([packet(b"aa")])
        client = GdbRspClient(transport, timeout_s=0.1)
        assert client.read_memory(0x1000, 8, chunk_size=4) == b"\xaa"

    def test_write_memory_sends_m_and_accepts_ok(self) -> None:
        transport = ScriptedTransport([packet(b"OK")])
        client = GdbRspClient(transport, timeout_s=0.1)
        client.write_memory(0x1000, b"\x01\x02")
        assert [sent for sent in transport.written if sent.startswith(b"$")] == [
            encode_packet(write_memory_command(0x1000, b"\x01\x02"))
        ]

    def test_an_error_reply_raises(self) -> None:
        transport = ScriptedTransport([packet(b"E14")])
        client = GdbRspClient(transport, timeout_s=0.1)
        with pytest.raises(RspRemoteError):
            client.read_memory(0x1000, 4)

    def test_query_supported_parses_features(self) -> None:
        transport = ScriptedTransport([packet(b"PacketSize=1000;swbreak+")])
        client = GdbRspClient(transport, timeout_s=0.1)
        assert client.query_supported() == {"PacketSize": "1000", "swbreak+": ""}

    def test_query_supported_tolerates_a_silent_server(self) -> None:
        class SilentTransport(ScriptedTransport):
            def read(self, size: int, timeout_s: float) -> bytes:
                del size, timeout_s
                raise RspTimeoutError("nothing arrived")

        client = GdbRspClient(SilentTransport([]), timeout_s=0.01)
        assert client.query_supported() == {}

    def test_an_unexpected_byte_is_a_protocol_error(self) -> None:
        client = GdbRspClient(ScriptedTransport([b"X"]), timeout_s=0.1)
        with pytest.raises(RspProtocolError):
            client.request(b"m0,1")
