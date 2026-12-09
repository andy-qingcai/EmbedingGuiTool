"""ParserSpec: the active kind is checked, the dict round trip is lossless, loading is lenient."""

from __future__ import annotations

import json

import pytest

from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.spec import BYTE_ORDERS, ParseKind, ParserSpec, split_field_names


class TestValidated:
    """Only the active kind's fields are looked at; a usable spec comes back unchanged."""

    def test_the_text_kinds_need_no_fields(self) -> None:
        for kind in (ParseKind.AUTO, ParseKind.KEY_VALUE):
            spec = ParserSpec(kind=kind)
            assert spec.validated() is spec

    def test_an_invalid_regex_field_does_not_block_the_other_text_kinds(self) -> None:
        # Whatever was typed for another kind is carried along, not judged.
        spec = ParserSpec(kind=ParseKind.AUTO, pattern="(", delimiter="   ")
        assert spec.validated() is spec

    def test_a_regex_without_a_named_group_is_rejected(self) -> None:
        with pytest.raises(ParserSpecError, match="命名分组"):
            ParserSpec(kind=ParseKind.REGEX, pattern=r"\d+").validated()

    @pytest.mark.parametrize("pattern", ["", "(", "(?P<a>[", "(?P<a>x)(?P<b>"])
    def test_an_unusable_regex_is_rejected(self, pattern: str) -> None:
        with pytest.raises(ParserSpecError):
            ParserSpec(kind=ParseKind.REGEX, pattern=pattern).validated()

    def test_a_regex_with_named_groups_is_accepted(self) -> None:
        spec = ParserSpec(kind=ParseKind.REGEX, pattern=r"t=(?P<temp>[\d.]+) h=(?P<hum>\d+)")
        assert spec.validated() is spec

    def test_a_delimited_spec_accepts_auto_single_whitespace_and_a_literal(self) -> None:
        for delimiter in (None, " ", "\t", ",", ";", "|"):
            spec = ParserSpec(kind=ParseKind.DELIMITED, delimiter=delimiter)
            assert spec.validated() is spec

    @pytest.mark.parametrize("delimiter", ["", "   ", "\t ", " \t ", " " * 9, "abcdefghi"])
    def test_a_delimited_spec_rejects_other_whitespace_and_overlong_delimiters(
        self, delimiter: str
    ) -> None:
        with pytest.raises(ParserSpecError):
            ParserSpec(kind=ParseKind.DELIMITED, delimiter=delimiter).validated()

    def test_the_binary_kind_is_checked_by_the_frame_layout(self) -> None:
        good = ParserSpec.binary(frame_header_hex="AA 55", frame_length=6, field_format="<HH")
        assert good.validated() is good
        with pytest.raises(ParserSpecError, match="帧长"):
            ParserSpec.binary(
                frame_header_hex="AA 55", frame_length=3, field_format="HH"
            ).validated()


class TestRoundTrip:
    """``to_dict`` -> ``from_dict`` gives an equal spec with JSON-safe values only."""

    @pytest.mark.parametrize(
        "spec",
        [
            ParserSpec(),
            ParserSpec(kind=ParseKind.DELIMITED, delimiter=";", header=False),
            ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<v>\d+)"),
            ParserSpec.binary(
                frame_header_hex="aa55",
                frame_length=13,
                byte_order=">",
                field_format="BB8sB",
                field_names=("len", "seq", "xor"),
            ),
        ],
        ids=["auto", "delimited", "regex", "binary"],
    )
    def test_every_field_survives(self, spec: ParserSpec) -> None:
        data = spec.to_dict()
        assert all(isinstance(v, (str, int, bool, list, type(None))) for v in data.values())
        assert ParserSpec.from_dict(data) == spec

    def test_absent_optionals_are_absent_from_the_dict(self) -> None:
        data = ParserSpec().to_dict()
        assert "delimiter" not in data and "header" not in data
        assert data["field_names"] == []

    def test_the_dict_survives_a_real_json_round_trip(self) -> None:
        spec = ParserSpec.binary(frame_header_hex="AA 55", frame_length=13, field_format="BB8sB")
        data = json.loads(json.dumps(spec.to_dict()))
        assert ParserSpec.from_dict(data) == spec

    def test_junk_falls_back_to_the_defaults_field_by_field(self) -> None:
        spec = ParserSpec.from_dict(
            {
                "kind": "no-such-kind",
                "delimiter": 5,
                "header": "yes",
                "pattern": 42,
                "frame_header_hex": None,
                "frame_length": -3,
                "byte_order": "=",
                "field_format": [],
                "field_names": {"a": 1},
                "unknown_key": "ignored",
            }
        )
        assert spec == ParserSpec()

    def test_wrong_types_keep_the_usable_parts(self) -> None:
        spec = ParserSpec.from_dict(
            {
                "kind": "BINARY",
                "delimiter": "",
                "frame_length": True,
                "byte_order": ">",
                "field_names": ["a", " ", 7, "b"],
            }
        )
        assert spec.kind is ParseKind.BINARY
        assert spec.delimiter is None  # an empty string would be an invalid delimiter
        assert spec.frame_length == 0  # bool is not a length
        assert spec.byte_order == ">"
        assert spec.field_names == ("a", "b")


    def test_field_names_typed_as_one_string_are_split(self) -> None:
        # A hand-written settings file may give the names the way the field does.
        spec = ParserSpec.from_dict({"kind": "binary", "field_names": "len seq,xor"})
        assert spec.field_names == ("len", "seq", "xor")
        stripped = ParserSpec.from_dict({"kind": "binary", "field_names": ["a", " b ", ""]})
        assert stripped.field_names == ("a", "b")


class TestConstructors:
    def test_replacing_coerces_a_kind_given_as_text(self) -> None:
        spec = ParserSpec().replacing(kind="Delimited", header=True)
        assert spec.kind is ParseKind.DELIMITED and spec.header is True

    def test_replacing_rejects_an_unknown_kind(self) -> None:
        with pytest.raises(ParserSpecError):
            ParserSpec().replacing(kind="csv")

    def test_binary_takes_field_names_as_one_string(self) -> None:
        spec = ParserSpec.binary(
            frame_header_hex="AA 55",
            frame_length=13,
            field_format="BB8sB",
            field_names="len, seq  xor",
        )
        assert spec.kind is ParseKind.BINARY
        assert spec.field_names == ("len", "seq", "xor")

    def test_binary_rejects_an_unknown_field(self) -> None:
        with pytest.raises(TypeError):
            ParserSpec.binary(nonsense=1)

    def test_split_field_names_ignores_empty_pieces(self) -> None:
        assert split_field_names(" a,, b\t c ") == ("a", "b", "c")
        assert split_field_names("") == ()

    def test_byte_orders_are_the_two_struct_prefixes(self) -> None:
        assert BYTE_ORDERS == ("<", ">")
