"""Plot-tool bounded context: turn bytes from a serial session or a file into curves.

Same four layers and the same ingest -> process -> display rule as the other tools::

    domain          pure Python: parser specs, text parsers, frame decoder, bounded store
    application     use cases (PlotApi), stream pipeline, ports, worker runtime
    infrastructure  adapters: the serial tool's published facade, file readers
    presentation    Qt line chart and controls (the display stage)

The tool never owns a serial port. It reads through the facade the serial tool
publishes (``egt.serial.api``): either by subscribing to a session the user
already opened there, or by asking that service to open one on its behalf - so a
port always has exactly one owner.
"""
