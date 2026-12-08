"""PPK2-tool bounded context: Nordic Power Profiler Kit II power profiling.

Same four layers and the same ingest -> process -> display rule as the serial tool::

    domain          pure Python: protocol facts, sample conversion, value objects
    application     use cases (Ppk2Api), processing pipeline, ports, worker runtime
    infrastructure  USB CDC gateway (pyserial), byte-level mock device, npz capture
    presentation    Qt chart and controls (the display stage)

The protocol layer is ported from the user's verified ``ppk2_mcp`` project
(/Users/andylos/mcp_gen/PPK2): self-developed against Nordic's open-source
ppk app, checked on real hardware, no dependency on the GPLv2 ppk2-api.
"""
