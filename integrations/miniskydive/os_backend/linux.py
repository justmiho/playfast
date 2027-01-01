"""Linux / POSIX `HostOSBackend` implementation with tri-state graceful degradation.

Supports Linux X11/Wayland hosts via upstream `skydive_agent.actions.linux_executor`
while returning `None` / `"unknown"` for capabilities unavailable under Wayland or
headless sessions without raising errors or fabricating fake states.
"""
from __future__ import annotations

import io
import os
from pathlib import Path
import shutil
import subprocess
import sys
from typing import Any

from .base import DesktopStateSnapshot, HostOSBackend, TriStateBool


class _PosixScreenImage:
    """Lightweight screen image wrapper exposing `.rgb`, `.display_bounds`, `.display_id`, and `.encode()`."""

    def __init__(
        self,
        rgb: Any,
        display_bounds: tuple[int, int, int, int],
        display_id: str | int,
    ) -> None:
        self.rgb = rgb
        self.display_bounds = (
            int(display_bounds[0]),
            int(display_bounds[1]),
            max(1, int(display_bounds[2])),
            max(1, int(display_bounds[3])),
        )
        self.display_id = str(display_id)

    def encode(self, *, jpeg_quality: int = 65, seq: int = 0) -> Any:
        from skydive_agent.types import ScreenFrame

        buf = io.BytesIO()
        self.rgb.save(buf, format="JPEG", quality=int(jpeg_quality))
        return ScreenFrame(
            jpeg_bytes=buf.getvalue(),
            width=self.rgb.width,
            height=self.rgb.height,
            seq=seq,
            display_bounds=self.display_bounds,
            display_id=self.display_id,
        )


def _screen_frame_to_posix_image(frame: Any) -> _PosixScreenImage:
    from PIL import Image

    with Image.open(io.BytesIO(frame.jpeg_bytes)) as im:
        rgb = im.convert("RGB")
    raw_bounds = getattr(frame, "display_bounds", None)
    if raw_bounds is not None and len(raw_bounds) == 4:
        dbounds = (int(raw_bounds[0]), int(raw_bounds[1]), max(1, int(raw_bounds[2])), max(1, int(raw_bounds[3])))
    else:
        dbounds = (0, 0, max(1, rgb.width), max(1, rgb.height))
    did = getattr(frame, "display_id", None)
    return _PosixScreenImage(rgb, dbounds, "1" if did is None else str(did))


def _crop_generic_screen_image(
    raw_image: Any,
    roi_bounds: tuple[int, int, int, int],
    *,
    max_edge: int,
) -> tuple[Any, tuple[int, int, int, int]]:
    from PIL import Image

    img_cls = type(raw_image)
    mon_x, mon_y, mon_w, mon_h = (
        int(raw_image.display_bounds[0]),
        int(raw_image.display_bounds[1]),
        max(2, int(raw_image.display_bounds[2])),
        max(2, int(raw_image.display_bounds[3])),
    )
    mon_bounds = (mon_x, mon_y, mon_w, mon_h)
    crop_x, crop_y, crop_w, crop_h = (
        int(roi_bounds[0]),
        int(roi_bounds[1]),
        max(2, int(roi_bounds[2])),
        max(2, int(roi_bounds[3])),
    )
    crop_w = min(mon_w, crop_w)
    crop_h = min(mon_h, crop_h)
    crop_x = max(mon_x, min(crop_x, mon_x + mon_w - crop_w))
    crop_y = max(mon_y, min(crop_y, mon_y + mon_h - crop_h))

    rel_x = max(0, min(raw_image.rgb.width - 2, crop_x - mon_x))
    rel_y = max(0, min(raw_image.rgb.height - 2, crop_y - mon_y))
    rel_x2 = max(rel_x + 2, min(raw_image.rgb.width, rel_x + crop_w))
    rel_y2 = max(rel_y + 2, min(raw_image.rgb.height, rel_y + crop_h))
    eff_bounds = (mon_x + rel_x, mon_y + rel_y, rel_x2 - rel_x, rel_y2 - rel_y)

    cropped = raw_image.rgb.crop((rel_x, rel_y, rel_x2, rel_y2))
    eff_max_edge = max(960, int(max_edge)) if max_edge > 0 else 0
    longest = max(cropped.width, cropped.height)
    if eff_max_edge > 0 and longest > eff_max_edge:
        scale = eff_max_edge / float(longest)
        cropped = cropped.resize(
            (max(2, int(round(cropped.width * scale))), max(2, int(round(cropped.height * scale)))),
            Image.Resampling.LANCZOS,
        )
    return img_cls(cropped, eff_bounds, raw_image.display_id), mon_bounds


class LinuxHostOSBackend(HostOSBackend):
    """Linux desktop backend with X11/Wayland tri-state degradation."""

    device_target = "linux"

    def list_displays(self) -> list[dict[str, Any]]:
        try:
            from skydive_agent.actions import linux_executor as lin_mod

            if hasattr(lin_mod, "list_linux_displays"):
                return list(lin_mod.list_linux_displays())
        except Exception:
            pass
        return [{"id": 1, "device": "default", "left": 0, "top": 0, "width": 1920, "height": 1080, "primary": True}]

    def resolve_display(self, display_target: str) -> dict[str, Any]:
        try:
            from skydive_agent.actions import linux_executor as lin_mod

            if hasattr(lin_mod, "resolve_linux_display"):
                return dict(lin_mod.resolve_linux_display(display_target))
        except Exception:
            pass
        disps = self.list_displays()
        return disps[0]

    def capture_screen(self, *, max_edge: int, display_target: str) -> Any:
        from skydive_agent.actions.linux_executor import capture_linux_screen

        eff_max_edge = int(max_edge) if int(max_edge) > 0 else 16384
        frame = capture_linux_screen(
            max_edge=eff_max_edge,
            jpeg_quality=95 if int(max_edge) <= 0 else 92,
            seq=0,
            display_target=display_target,
        )
        return _screen_frame_to_posix_image(frame)

    def crop_roi_image(
        self,
        raw_image: Any,
        roi_bounds: tuple[int, int, int, int],
        *,
        max_edge: int,
    ) -> tuple[Any, tuple[int, int, int, int]]:
        return _crop_generic_screen_image(raw_image, roi_bounds, max_edge=max_edge)

    def create_executor(
        self,
        *,
        input_proxy: Any,
        display_target: str,
        click_hover_ms: int = 26,
        click_hold_ms: int = 39,
    ) -> Any:
        from skydive_agent.actions.executor import make_platform_executor

        return make_platform_executor(
            target="linux",
            dry_run=False,
            coord_space="pixel",
            display_target=display_target,
        )

    def launch_detached(self, target: str) -> bool:
        cleaned = (target or "").strip()
        if not cleaned:
            return False
        opener = shutil.which("xdg-open")
        cmd = [opener, cleaned] if (opener and "://" in cleaned) else [cleaned]
        try:
            subprocess.Popen(
                cmd,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=True,
                close_fds=True,
            )
            return True
        except Exception:
            return False

    def query_desktop_state(self) -> DesktopStateSnapshot:
        # Interface-only skeleton: returns tri-state None/"unknown" for silent upper-layer degradation.
        return DesktopStateSnapshot()

    def focus_window(self, query: str) -> TriStateBool:
        return None

    def paste_text_via_clipboard(self, text: str) -> TriStateBool:
        return None


class FallbackPosixHostOSBackend(HostOSBackend):
    """Fallback POSIX/macOS backend when running bridge utilities on non-Windows/Linux dev hosts."""

    def __init__(self, platform_name: str = sys.platform) -> None:
        super().__init__()
        self._platform_name = (platform_name or sys.platform).lower()
        self.device_target = "macos" if self._platform_name.startswith("darwin") else "linux"

    def list_displays(self) -> list[dict[str, Any]]:
        if self.device_target == "macos":
            try:
                from skydive_agent.actions import executor as exec_mod

                if hasattr(exec_mod, "list_macos_displays"):
                    return list(exec_mod.list_macos_displays())
            except Exception:
                pass
        return [{"id": 1, "device": "default", "left": 0, "top": 0, "width": 1920, "height": 1080, "primary": True}]

    def resolve_display(self, display_target: str) -> dict[str, Any]:
        disps = self.list_displays()
        return disps[0]

    def capture_screen(self, *, max_edge: int, display_target: str) -> Any:
        if self.device_target == "macos" and sys.platform == "darwin":
            from skydive_agent.actions.executor import capture_macos_screen

            eff_max_edge = int(max_edge) if int(max_edge) > 0 else 16384
            frame = capture_macos_screen(
                max_edge=eff_max_edge,
                jpeg_quality=95 if int(max_edge) <= 0 else 92,
                seq=0,
                display_target=display_target,
            )
            return _screen_frame_to_posix_image(frame)
        raise NotImplementedError(
            f"capture_screen is not supported by FallbackPosixHostOSBackend on platform '{self._platform_name}'"
        )

    def crop_roi_image(
        self,
        raw_image: Any,
        roi_bounds: tuple[int, int, int, int],
        *,
        max_edge: int,
    ) -> tuple[Any, tuple[int, int, int, int]]:
        return _crop_generic_screen_image(raw_image, roi_bounds, max_edge=max_edge)

    def create_executor(
        self,
        *,
        input_proxy: Any,
        display_target: str,
        click_hover_ms: int = 26,
        click_hold_ms: int = 39,
    ) -> Any:
        from skydive_agent.actions.executor import make_platform_executor

        return make_platform_executor(
            target=self.device_target,
            dry_run=False,
            coord_space="pixel",
            display_target=display_target,
        )

    def launch_detached(self, target: str) -> bool:
        cleaned = (target or "").strip()
        if not cleaned:
            return False
        opener = shutil.which("open") if self.device_target == "macos" else shutil.which("xdg-open")
        cmd = [opener, cleaned] if opener else [cleaned]
        try:
            subprocess.Popen(
                cmd,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=True,
                close_fds=True,
            )
            return True
        except Exception:
            return False

    def query_desktop_state(self) -> DesktopStateSnapshot:
        return DesktopStateSnapshot()

    def focus_window(self, query: str) -> TriStateBool:
        return None

    def paste_text_via_clipboard(self, text: str) -> TriStateBool:
        return None
