"""Builds small, real ELF images with ``struct`` for the parser tests.

The images carry a section header table, a string table, a symbol table, two
LOAD-like program headers' worth of data and a GNU build id note. They are
not meant to run anywhere - only to exercise every field the reader looks at.
"""

from __future__ import annotations

import struct

BUILD_ID = bytes.fromhex("deadbeef01020304")


def _align(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


def _pad4(data: bytes) -> bytes:
    return data + b"\0" * ((4 - len(data) % 4) % 4)


def build_elf(
    *,
    bits: int = 32,
    little: bool = True,
    machine: int | None = None,
    build_id: bytes | None = BUILD_ID,
    with_segments: bool = True,
    symbols: list[tuple[str, int, int, int, int, int]] | None = None,
    text_size: int = 0x20,
    data_size: int = 0x10,
    bss_size: int = 0x40,
) -> bytes:
    """A valid ELF image of the requested class/endianness.

    ``symbols`` overrides the default table with ``(name, value, size, bind,
    type, section index)`` rows; the empty first entry is the caller's duty.
    ``text_size`` / ``data_size`` / ``bss_size`` change the three allocated
    sections so tests can grow or shrink an image between two builds.
    """
    if bits not in (32, 64):
        raise ValueError("bits must be 32 or 64")
    end = "<" if little else ">"
    is64 = bits == 64
    ehsize = 64 if is64 else 52
    phentsize = 56 if is64 else 32
    shentsize = 64 if is64 else 40
    symsize = 24 if is64 else 16
    phnum = 2 if with_segments else 0
    if machine is None:
        machine = 183 if is64 else 40

    # ---- string tables ---------------------------------------------------------------
    section_names = [
        ".text",
        ".data",
        ".bss",
        ".symtab",
        ".strtab",
        ".shstrtab",
        *((".note.gnu.build-id",) if build_id is not None else ()),
    ]
    shstrtab = b"\0"
    name_offsets: dict[str, int] = {}
    for name in section_names:
        name_offsets[name] = len(shstrtab)
        shstrtab += name.encode() + b"\0"

    symbols = symbols if symbols is not None else [
        # (name, value, size, bind, type, section index)
        ("", 0, 0, 0, 0, 0),  # the mandatory empty first entry
        ("main", 0x1000, 0x18, 1, 2, 1),
        ("helper", 0x1018, 0x08, 0, 2, 1),
        ("counter", 0x2000, 0x04, 1, 1, 2),
        ("bss_buf", 0x2010, 0x40, 1, 1, 3),
        ("external", 0, 0, 1, 2, 0),
    ]
    strtab = b"\0"
    string_offsets: dict[str, int] = {}
    for name, _value, _size, _bind, _type, _section in symbols:
        if not name:
            continue
        string_offsets[name] = len(strtab)
        strtab += name.encode() + b"\0"

    symtab = b""
    for name, value, size, bind, symbol_type, section_index in symbols:
        info = (bind << 4) | symbol_type
        if is64:
            symtab += struct.pack(
                end + "IBBHQQ",
                string_offsets.get(name, 0),
                info,
                0,
                section_index,
                value,
                size,
            )
        else:
            symtab += struct.pack(
                end + "IIIBBH",
                string_offsets.get(name, 0),
                value,
                size,
                info,
                0,
                section_index,
            )

    note = b""
    if build_id is not None:
        note = (
            struct.pack(end + "III", 4, len(build_id), 3)
            + b"GNU\0"
            + _pad4(build_id)
        )

    blobs: dict[str, bytes] = {
        ".text": b"\x11" * text_size,
        ".data": b"\x22" * data_size,
        ".symtab": symtab,
        ".strtab": strtab,
        ".shstrtab": shstrtab,
    }
    if build_id is not None:
        blobs[".note.gnu.build-id"] = note

    section_specs: list[tuple[str, int, int, int, int, int, int, int, int]] = [
        # (name, type, flags, addr, size, link, info, align, entsize)
        (".text", 1, 0x6, 0x1000, text_size, 0, 0, 4, 0),
        (".data", 1, 0x3, 0x2000, data_size, 0, 0, 4, 0),
        (".bss", 8, 0x3, 0x2010, bss_size, 0, 0, 4, 0),
        (".symtab", 2, 0, 0, len(symtab), 5, 3, 4, symsize),
        (".strtab", 3, 0, 0, len(strtab), 0, 0, 1, 0),
        (".shstrtab", 3, 0, 0, len(shstrtab), 0, 0, 1, 0),
    ]
    if build_id is not None:
        section_specs.append((".note.gnu.build-id", 7, 0x2, 0x3000, len(note), 0, 0, 4, 0))

    # ---- layout ----------------------------------------------------------------------
    cursor = _align(ehsize + phnum * phentsize, 8)
    offsets: dict[str, int] = {}
    for name, *_rest in section_specs:
        if name not in blobs:
            continue
        cursor = _align(cursor, 4)
        offsets[name] = cursor
        cursor += len(blobs[name])
    shoff = _align(cursor, 8)
    total = shoff + shentsize * (len(section_specs) + 1)
    image = bytearray(total)

    for name, data in blobs.items():
        start = offsets[name]
        image[start : start + len(data)] = data

    # ---- program headers -------------------------------------------------------------
    text_offset = offsets[".text"]
    text_size = len(blobs[".text"])
    if with_segments:
        if is64:
            load_text = struct.pack(
                end + "IIQQQQQQ", 1, 5, text_offset, 0x1000, 0x1000, text_size, text_size, 4
            )
            load_data = struct.pack(
                end + "IIQQQQQQ",
                1,
                6,
                offsets[".data"],
                0x2000,
                0x2000,
                len(blobs[".data"]),
                len(blobs[".data"]),
                8,
            )
        else:
            load_text = struct.pack(
                end + "IIIIIIII", 1, text_offset, 0x1000, 0x1000, text_size, text_size, 5, 4
            )
            load_data = struct.pack(
                end + "IIIIIIII",
                1,
                offsets[".data"],
                0x2000,
                0x2000,
                len(blobs[".data"]),
                len(blobs[".data"]),
                6,
                8,
            )
        image[ehsize : ehsize + phentsize] = load_text
        image[ehsize + phentsize : ehsize + 2 * phentsize] = load_data

    # ---- ELF header ------------------------------------------------------------------
    ident = b"\x7fELF" + bytes(
        [2 if is64 else 1, 1 if little else 2, 1, 0, 0]
    ) + b"\0" * 7
    if is64:
        header = struct.pack(
            end + "HHIQQQIHHHHHH",
            2,  # ET_EXEC
            machine,
            1,
            0x1000,
            ehsize,
            shoff,
            0x5000000,
            ehsize,
            phentsize,
            phnum,
            shentsize,
            len(section_specs) + 1,
            6,
        )
    else:
        header = struct.pack(
            end + "HHIIIIIHHHHHH",
            2,
            machine,
            1,
            0x1000,
            ehsize,
            shoff,
            0x5000000,
            ehsize,
            phentsize,
            phnum,
            shentsize,
            len(section_specs) + 1,
            6,
        )
    image[:16] = ident
    image[16 : 16 + len(header)] = header

    # ---- section headers -------------------------------------------------------------
    section_format = end + ("IIQQQQIIQQ" if is64 else "IIIIIIIIII")
    null = struct.pack(section_format, *([0] * 10))
    image[shoff : shoff + shentsize] = null
    for number, (name, s_type, flags, addr, size, link, info, align, entsize) in enumerate(
        section_specs, start=1
    ):
        entry = struct.pack(
            section_format,
            name_offsets[name],
            s_type,
            flags,
            addr,
            offsets.get(name, 0),
            size,
            link,
            info,
            align,
            entsize,
        )
        start = shoff + number * shentsize
        image[start : start + shentsize] = entry

    return bytes(image)


def corrupt_magic(data: bytes) -> bytes:
    return b"NOTELF" + data[6:]


def truncate(data: bytes, keep: int) -> bytes:
    return data[:keep]
