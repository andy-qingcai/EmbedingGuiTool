"""Firmware analysis bounded context: read ELF images and GNU ld maps.

Same four layers and the same ingest -> process -> display rule as the other
tools::

    domain          pure Python: the ELF reader, the GNU ld map reader, read models
    application     use cases (FirmwareApi), the worker service, ports
    infrastructure  adapters: the bounded file reader
    presentation    Qt pane: overview, memory layout, symbols (the display stage)

The tool opens no port and talks to no device: it reads files the user picks.
``composition.py`` is the tool-local object graph used by the no-argument
module constructor; the workbench composition root may inject a service
instead.
"""
