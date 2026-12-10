"""Errors of the production-test domain (all user-visible messages are Chinese)."""

from __future__ import annotations

from egt.shared.errors import EgtError


class AutotestError(EgtError):
    """Base class for every failure of this tool."""


class PlanError(AutotestError):
    """The test plan is not valid JSON or violates the schema."""


class RunError(AutotestError):
    """A run cannot start or cannot continue (no source, wrong state)."""
