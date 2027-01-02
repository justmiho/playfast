"""Platform-neutral `HostOSBackend` contract with tri-state capability semantics.

Tri-state convention (`docs/miniskydive-upstream-sync.md` §一.2):
  - Boolean OS probes return `bool | None` (`None` = unsupported or undetectable on current OS/session).
  - IME state returns `"en" | "cjk" | "unknown"` (`"unknown"` = unsupported or undetectable).
  - Upper-layer plugins must degrade silently to pure-vision behavior when a field is `None` / `"unknown"`.
"""
from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import dataclass
import os
from pathlib import Path
import sys
from typing import Any, Literal

TriStateBool = bool | None
TriStateIME = Literal["en", "cjk", "unknown"]


@dataclass(frozen=True)
class DesktopStateSnapshot:
    """Point-in-time snapshot of foreground/background windows, text focus, IME, and cursor state."""

    window_title: str | None = None
    process_name: str | None = None
    window_rect: tuple[int, int, int, int] | None = None
    is_elevated: TriStateBool = None
    focus_id: int | str | None = None
    has_text_caret: TriStateBool = None
    ime_mode: TriStateIME = "unknown"
    cursor_busy: TriStateBool = None
    open_windows: tuple[str, ...] = ()

    def state_signature(self) -> tuple[Any, ...]:
        """Compact fingerprint used to detect non-pixel OS focus/window transitions."""
        return (
            self.window_title,
            self.process_name,
            self.window_rect,
            self.focus_id,
            self.has_text_caret,
            self.ime_mode,
            self.open_windows,
        )


class HostOSBackend(ABC):
    """Unified OS abstraction interface consumed by `host_bridge.py` and `plugins/`."""

    device_target: str = "windows"
    protect_self: bool = False

    def is_foreground_protected(self) -> bool:
        """Return True when `protect_self` is enabled and the foreground window belongs to Playfast."""
        return False

    # ------------------------------------------------- process & pipe bootstrap
    def configure_binary_stdio(self) -> tuple[Any, Any]:
        """Put stdin/stdout into binary mode, redirect textual `sys.stdout` prints to `sys.stderr`."""
        raw_in = sys.stdin.buffer
        raw_out = sys.stdout.buffer
        sys.stdout = sys.stderr
        return raw_in, raw_out

    def register_dll_directories(self, dirs: list[Path]) -> None:
        """Register native shared-library search paths (e.g. offline voice pack ONNX DLLs)."""
        return None

    def init_process_environment(self) -> None:
        """Initialize per-process OS settings (e.g. Per-Monitor V2 DPI awareness on Windows)."""
        return None

    # ------------------------------------------------- display & screen capture
    @abstractmethod
    def list_displays(self) -> list[dict[str, Any]]:
        """Return connected displays as `[{"id", "left", "top", "width", "height", "primary", ...}]`."""

    @abstractmethod
    def resolve_display(self, display_target: str) -> dict[str, Any]:
        """Resolve `display_target` (`"auto"`, `"1"`, device path, etc.) to a display dict."""

    @abstractmethod
    def capture_screen(self, *, max_edge: int, display_target: str) -> Any:
        """Capture full monitor image object supporting `.rgb`, `.display_bounds`, `.display_id`, `.encode(...)`."""

    @abstractmethod
    def crop_roi_image(
        self,
        raw_image: Any,
        roi_bounds: tuple[int, int, int, int],
        *,
        max_edge: int,
    ) -> tuple[Any, tuple[int, int, int, int]]:
        """Crop a 1:1 native-pixel full-monitor image to `roi_bounds`, returning `(cropped_image, monitor_bounds)`."""

    def capture_roi_image(
        self,
        *,
        display_target: str,
        roi_bounds: tuple[int, int, int, int],
        max_edge: int,
    ) -> tuple[Any, tuple[int, int, int, int]]:
        """Capture native 1:1 screen pixels and crop to `roi_bounds`."""
        raw_image = self.capture_screen(max_edge=0, display_target=display_target)
        return self.crop_roi_image(raw_image, roi_bounds, max_edge=max_edge)

    # ------------------------------------------------- input execution & safety
    @abstractmethod
    def create_executor(
        self,
        *,
        input_proxy: Any,
        display_target: str,
        click_hover_ms: int = 26,
        click_hold_ms: int = 39,
    ) -> Any:
        """Create the host `ActionExecutor` instance."""

    def release_held_inputs(self, executor: Any) -> int:
        """Release any stateful held mouse buttons (`mouse_down`) so the OS pointer never gets stuck."""
        if executor is not None and hasattr(executor, "release_all_held_buttons"):
            try:
                return int(executor.release_all_held_buttons())
            except Exception:
                return 0
        return 0

    def has_held_inputs(self, executor: Any) -> bool:
        """Return True if stateful mouse buttons (`mouse_down`) are currently held on `executor`."""
        if executor is not None and hasattr(executor, "held_buttons_snapshot"):
            try:
                return bool(executor.held_buttons_snapshot())
            except Exception:
                return False
        return False

    def install_executor_hooks(self, backend_getter: Any = None) -> None:
        """Install non-invasive OS hooks onto upstream platform executor classes (e.g. detached `open_app`)."""
        return None

    def is_elevation_error(self, err: str | None) -> bool:
        """Return True if `err` indicates an OS privilege/UIPI isolation block."""
        return False

    def rewrite_elevation_error(self, err: str) -> str:
        """Rewrite upstream standalone elevation error message for Playfast's controlled-host architecture."""
        return err

    # ------------------------------------------------- process & desktop probes
    @abstractmethod
    def launch_detached(self, target: str) -> bool:
        """Launch an application or URL detached from the bridge's process tree / Job Object."""

    def query_desktop_state(self) -> DesktopStateSnapshot:
        """Probe active window, focus caret, IME state, and busy cursor (tri-state graceful fallback)."""
        return DesktopStateSnapshot()

    def is_cursor_busy(self) -> TriStateBool:
        """Return True if OS cursor is wait/app-starting, False if normal, or None if undetectable."""
        return None

    def focus_window(self, query: str) -> TriStateBool:
        """Bring a matching visible top-level window to foreground; returns None if unsupported."""
        return None

    def focus_window_status(self, query: str) -> tuple[TriStateBool, str | None]:
        """Bring a matching window to foreground, returning `(matched_or_none, error_reason)`."""
        matched = self.focus_window(query)
        if matched is None:
            return None, "focus_window_unsupported_on_host_os"
        if matched:
            return True, None
        return False, f"window_not_found:{query}"

    def paste_text_via_clipboard(self, text: str) -> TriStateBool:
        """Write Unicode text into OS clipboard (without restoring old clipboard); None if unsupported."""
        return None

    def preferred_paste_hotkey(self, snapshot: DesktopStateSnapshot | None = None) -> tuple[str, ...]:
        """Return the OS shortcut keys used to paste clipboard contents into the active window."""
        return ("ctrl", "v")

    def get_playfast_data_dir(self) -> Path:
        """Return persistent per-user Playfast runtime data directory (survives portable app upgrades)."""
        xdg = os.environ.get("XDG_DATA_HOME", "").strip()
        base = Path(xdg) if xdg else (Path.home() / ".local" / "share")
        return base / "playfast"

    def path_exists_on_host(self, raw_path: str) -> TriStateBool:
        """Return True/False if `raw_path` is a checkable local filesystem path on this host, else None."""
        cleaned = (raw_path or "").strip().strip("\"'`")
        if not cleaned or "://" in cleaned or cleaned.startswith(("\\\\", "//")):
            return None
        try:
            expanded = os.path.expandvars(os.path.expanduser(cleaned))
            if expanded.startswith(("\\\\", "//")):
                return None
            p = Path(expanded)
            if not p.is_absolute():
                return None
            return p.exists()
        except Exception:
            return None
