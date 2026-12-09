"""Heatmap bounded context: fixed-length binary frames become a grid heat map.

Same four layers and the same ingest -> process -> display rule as the other tools::

    domain          pure Python: the frame spec, the matrix frame decoder, cells, the frame store
    application     use cases (HeatmapApi), the frame pipeline, ports, worker runtime
    infrastructure  adapters: the serial tool's published facade, file readers
    presentation    Qt grid, colour maps, playback controls (the display stage)

The tool never owns a serial port. It reads through the facade the serial tool
publishes (``egt.serial.api``): either by subscribing to a session the user
already opened there, or by asking that service to open one on its behalf - so a
port always has exactly one owner.
"""
