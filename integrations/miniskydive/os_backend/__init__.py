"""OS-level platform abstraction layer for Playfast's MiniSkydive bridge.

Per `docs/miniskydive-upstream-sync.md`, `host_bridge.py` and all cross-platform
intelligence plugins under `plugins/` MUST remain strictly OS-agnostic and route
every operating-system interaction through `HostOSBackend`.
"""
from __future__ import annotations

import sys

from .base import DesktopStateSnapshot, HostOSBackend, TriStateBool, TriStateIME

_ACTIVE_BACKEND: HostOSBackend | None = None


def create_host_os_backend(platform_name: str | None = None) -> HostOSBackend:
    plat = (platform_name or sys.platform).lower()
    if plat.startswith("win"):
        from .windows import WindowsHostOSBackend

        return WindowsHostOSBackend()
    if plat.startswith("linux"):
        from .linux import LinuxHostOSBackend

        return LinuxHostOSBackend()
    from .linux import FallbackPosixHostOSBackend

    return FallbackPosixHostOSBackend(plat)


def get_host_os_backend() -> HostOSBackend:
    global _ACTIVE_BACKEND
    if _ACTIVE_BACKEND is None:
        _ACTIVE_BACKEND = create_host_os_backend()
    return _ACTIVE_BACKEND


__all__ = [
    "DesktopStateSnapshot",
    "HostOSBackend",
    "TriStateBool",
    "TriStateIME",
    "create_host_os_backend",
    "get_host_os_backend",
]
