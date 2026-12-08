"""Filesystem locations (shared kernel).

Workspace rule (platform convention): sampling data always lands on disk under
``<workspace>/sessions/<tool>_<timestamp>/``. The workspace is ``EGT_WORKSPACE``
when set, else the current directory when it is writable, else ``~/egt_workspace``
(a GUI launch from Finder/Explorer starts with an unusable current directory).
"""

from __future__ import annotations

import os
import sys
from collections.abc import Mapping
from datetime import datetime
from pathlib import Path

APP_NAME = "EGT"
ENV_WORKSPACE = "EGT_WORKSPACE"


def _app_dir_name() -> str:
    """``EGT`` on macOS/Windows, lower-case ``egt`` where the XDG conventions apply."""
    return APP_NAME if sys.platform in ("darwin", "win32") else APP_NAME.lower()


def user_config_dir() -> Path:
    """Per-user configuration directory (settings, plugins). Not created here."""
    if sys.platform == "darwin":
        base = Path.home() / "Library" / "Application Support"
    elif sys.platform == "win32":
        base = Path(os.environ.get("APPDATA") or (Path.home() / "AppData" / "Roaming"))
    else:
        base = Path(os.environ.get("XDG_CONFIG_HOME") or (Path.home() / ".config"))
    return base / _app_dir_name()


def user_data_dir() -> Path:
    """Per-user data directory (logs, caches). Not created here."""
    if sys.platform == "darwin":
        base = Path.home() / "Library" / "Application Support"
    elif sys.platform == "win32":
        base = Path(os.environ.get("LOCALAPPDATA") or (Path.home() / "AppData" / "Local"))
    else:
        base = Path(os.environ.get("XDG_DATA_HOME") or (Path.home() / ".local" / "share"))
    return base / _app_dir_name()


def is_writable_dir(path: Path) -> bool:
    return path.is_dir() and os.access(path, os.W_OK)


def resolve_workspace_dir(env: Mapping[str, str] | None = None) -> Path:
    """Where this run puts its data: ``EGT_WORKSPACE`` > writable cwd > ``~/egt_workspace``."""
    environ = os.environ if env is None else env
    explicit = environ.get(ENV_WORKSPACE, "").strip()
    if explicit:
        return Path(explicit).expanduser()
    cwd = Path.cwd()
    if is_writable_dir(cwd):
        return cwd
    return Path.home() / "egt_workspace"


def timestamp_slug(now: datetime | None = None) -> str:
    """``YYYYmmdd_HHMMSS``, the directory suffix mandated by the convention."""
    return (now or datetime.now()).strftime("%Y%m%d_%H%M%S")


def run_sessions_dir(workspace: Path, tool: str, now: datetime | None = None) -> Path:
    """``<workspace>/sessions/<tool>_<timestamp>``: one directory per run and tool."""
    return workspace / "sessions" / f"{tool}_{timestamp_slug(now)}"
