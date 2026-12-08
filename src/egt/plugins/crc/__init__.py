"""CRC tool bounded context (built-in example plugin).

Subpackage layout follows the standard four layers; this context only needs
``domain`` (pure CRC algorithms) and ``presentation`` (Qt widget + tool
module). Keeping the package ``__init__`` free of imports means importing
``egt.plugins.crc`` never pulls Qt in.
"""
