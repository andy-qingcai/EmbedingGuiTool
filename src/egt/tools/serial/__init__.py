"""Serial-tool bounded context: multi-port serial studio.

Layers (dependency direction is strictly inward and downward)::

    domain          pure Python: config, stream model, session aggregate, codecs, framers
    application     use cases (SerialToolApi), processing pipeline, ports, worker runtime
    infrastructure  pyserial / virtual transports, port scanner, on-disk capture
    presentation    PyQt6 widgets; depends on application + domain only
"""
