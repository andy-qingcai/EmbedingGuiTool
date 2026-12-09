"""A map-shaped text fixture shared by the domain and GUI tests."""

from __future__ import annotations

MAP_TEXT = """\
Memory Configuration

Name             Origin             Length             Attributes
*default*        0x0000000000000000 0xffffffffffffffff
FLASH            0x08000000         0x00080000         xr
RAM              0x20000000         0x00020000         rw

Linker script and memory map

LOAD build/startup.o

.text           0x08000000      0x1234
 *(.text*)
 .text.main      0x08000000       0x100 build/main.o
                0x08000000                _stext = .
                0x08000020                main
                0x08000030                PROVIDE (__etext, .)
                0x08000040                PROVIDE_HIDDEN (hidden_alias = main)

.data           0x20000000      0x100
                0x20000000                _sdata = .
                0x20000000                counter = 0x10
                0x20000000                . = ALIGN (4);
                0x20000004                data_end

.bss            0x20000100      0x200
                0x20000100                __bss_start = .
this line is not a map line at all
                0x20000108                __bss_end

/* discarded input sections */
"""
