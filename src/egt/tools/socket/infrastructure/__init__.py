"""Socket-tool infrastructure: the standard-library socket adapter.

The only layer allowed to import ``socket``; it implements the application's
transport port and never decides on its own to open anything.
"""
