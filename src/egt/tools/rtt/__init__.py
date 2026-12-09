"""RTT terminal tool: SEGGER RTT through a J-Link GDB Server (GDB remote protocol).

The tool never owns the debug probe. It speaks the GDB Remote Serial Protocol to
a GDB Server the user already runs (J-Link GDB Server on ``127.0.0.1:2331`` by
default), reads the target's RTT control block and its ring buffers through
``m``/``M`` memory requests, and never opens a probe itself - so an IDE or a
J-Link session may keep the device.

Layers::

    domain          pure Python: control-block layout, ring-buffer arithmetic,
                    GDB RSP packet codec (no socket, no Qt)
    application     use cases (RttApi), DTOs, one worker thread that owns the
                    session and polls the up buffers
    infrastructure  stdlib-socket GDB RSP client and the RTT session adapter
    presentation    Qt pane, bridge to the GUI thread, tool module

No third-party dependency is added: sockets come from the standard library.
"""
