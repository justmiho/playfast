"""Windows `HostOSBackend` implementation & Stateful Apex Pro-Gamer Mouse Engine.

Encapsulates all Win32 `ctypes.windll` calls, `windows_executor` bindings, high-resolution
waitable timers, out-of-process `explorer.exe` / WMI detached app launching, UIPI elevation
diagnostics, tri-state window/focus/IME/cursor probes, and the stateful mouse kinematics
executor behind `HostOSBackend`.
"""
from __future__ import annotations

import asyncio
from bisect import bisect_left
import ctypes
import ctypes.wintypes as wt
import math
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import sys
import threading
import time
from typing import Any

from .base import DesktopStateSnapshot, HostOSBackend, TriStateBool, TriStateIME

_TIMER_TLS = threading.local()
_TIMER_K32_LOCK = threading.Lock()
_TIMER_K32: Any = None
_CREATE_WAITABLE_TIMER_HIGH_RESOLUTION = 0x00000002
_TIMER_ALL_ACCESS = 0x001F0003
_DRIVE_FIXED = 3
_EXECUTOR_HOOKS_INSTALLED = False
_ACTIVE_BACKEND_GETTER: Any = None


def _get_timer_kernel32() -> Any:
    global _TIMER_K32
    if _TIMER_K32 is not None:
        return _TIMER_K32
    with _TIMER_K32_LOCK:
        if _TIMER_K32 is None:
            k32 = ctypes.WinDLL("kernel32", use_last_error=True)
            k32.CreateWaitableTimerExW.argtypes = [wt.LPVOID, wt.LPCWSTR, wt.DWORD, wt.DWORD]
            k32.CreateWaitableTimerExW.restype = wt.HANDLE
            k32.SetWaitableTimer.argtypes = [
                wt.HANDLE,
                ctypes.POINTER(ctypes.c_int64),
                wt.LONG,
                wt.LPVOID,
                wt.LPVOID,
                wt.BOOL,
            ]
            k32.SetWaitableTimer.restype = wt.BOOL
            k32.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
            k32.WaitForSingleObject.restype = wt.DWORD
            k32.CloseHandle.argtypes = [wt.HANDLE]
            k32.CloseHandle.restype = wt.BOOL
            _TIMER_K32 = k32
    return _TIMER_K32


class _ThreadHRTimer:
    """Thread-local WaitableTimer owner that closes its Win32 handle when the thread exits."""

    __slots__ = ("handle", "_k32")

    def __init__(self, handle: int, k32: Any) -> None:
        self.handle = int(handle)
        self._k32 = k32

    def close(self) -> None:
        h = self.handle
        if h:
            self.handle = 0
            try:
                self._k32.CloseHandle(wt.HANDLE(h))
            except Exception:
                pass

    def __del__(self) -> None:
        self.close()


def _get_thread_hr_timer() -> int:
    if sys.platform != "win32":
        return 0
    holder = getattr(_TIMER_TLS, "timer", None)
    if holder is not None:
        return int(holder.handle)
    k32 = None
    try:
        k32 = _get_timer_kernel32()
        handle = int(
            k32.CreateWaitableTimerExW(
                None,
                None,
                _CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                _TIMER_ALL_ACCESS,
            )
            or 0
        )
    except Exception:
        handle = 0
    _TIMER_TLS.timer = _ThreadHRTimer(handle, k32) if (handle and k32 is not None) else _ThreadHRTimer(0, None)
    return handle


def _hr_sleep_ms(ms: float) -> None:
    """Sleep `ms` milliseconds using a thread-local high-resolution waitable timer (no global clock change)."""
    if ms <= 0.15:
        return
    if sys.platform == "win32":
        h = _get_thread_hr_timer()
        if h:
            due = ctypes.c_int64(-max(1, int(round(ms * 10000.0))))
            k32 = _get_timer_kernel32()
            if k32.SetWaitableTimer(wt.HANDLE(h), ctypes.byref(due), 0, None, None, False):
                k32.WaitForSingleObject(wt.HANDLE(h), max(15, int(ms) + 30))
                return
    time.sleep(ms / 1000.0)


def _jitter_ms(mean_ms: float, std_ms: float, low_ms: float, high_ms: float) -> float:
    return max(low_ms, min(high_ms, random.gauss(mean_ms, std_ms)))


def read_os_cursor_pos() -> tuple[int, int] | None:
    if sys.platform != "win32":
        return None
    pt = wt.POINT()
    try:
        u32, _, _, _, _ = _get_win32_probe_dlls()
        if u32.GetCursorPos(ctypes.byref(pt)):
            return int(pt.x), int(pt.y)
    except Exception:
        pass
    return None


def rewrite_playfast_uipi_error(err: str) -> str:
    """Adapt upstream standalone-app UIPI guidance to Playfast's controlled-host architecture."""
    legacy = "Please take over this step manually or click 'Restart as Admin' in Settings."
    replacement = (
        "Controlled PC Playfast is running as a standard user without PlayfastService. "
        "Please take over manually, or on the controlled PC open Playfast Settings -> "
        "'后台被控与管理员权限控制' (System Service) to install and enable PlayfastService (recommended), "
        "or restart the controlled Playfast as Administrator."
    )
    if legacy in err:
        return err.replace(legacy, replacement)
    return err


def _resolve_windows_app_path(name: str) -> str | None:
    """Look up an application executable via HKCU/HKLM `App Paths` registry keys."""
    if sys.platform != "win32" or not name:
        return None
    try:
        import winreg
    except ImportError:
        return None
    candidates = [name]
    if not name.lower().endswith(".exe"):
        candidates.append(name + ".exe")
    for hive in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
        for cand in candidates:
            subkey = rf"Software\Microsoft\Windows\CurrentVersion\App Paths\{cand}"
            try:
                with winreg.OpenKey(hive, subkey) as key:
                    val, _ = winreg.QueryValueEx(key, "")
                    resolved = os.path.expandvars(str(val or "").strip().strip('"'))
                    if resolved and os.path.exists(resolved):
                        return resolved
            except OSError:
                continue
    return None


def shell_open_detached(target: str) -> bool:
    """Launch a verified app or URL via out-of-process Desktop Shell (`explorer.exe`) / `Start-Process`."""
    if sys.platform != "win32":
        return False
    ps_script = (
        "$ErrorActionPreference = 'Stop'; "
        "$t = $env:PF_SHELL_OPEN_TARGET; "
        "if (-not $t) { exit 1 }; "
        "$launched = $false; "
        "try { "
        "  $sw = [activator]::CreateInstance([type]::GetTypeFromCLSID('9BA05972-F6A8-11CF-A442-00A0C90A8F39')); "
        "  $hwnd = 0; "
        "  $desk = $sw.FindWindowSW(0, 0, 8, [ref]$hwnd, 1); "
        "  if ($null -ne $desk -and $null -ne $desk.Document -and $null -ne $desk.Document.Application) { "
        "    $desk.Document.Application.ShellExecute($t); "
        "    $launched = $true "
        "  } "
        "} catch {} "
        "if (-not $launched) { "
        "  Start-Process -FilePath $t -ErrorAction Stop | Out-Null "
        "} "
        "exit 0"
    )
    env = dict(os.environ)
    env["PF_SHELL_OPEN_TARGET"] = target
    no_win = getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000)
    with_breakaway = no_win | getattr(subprocess, "CREATE_BREAKAWAY_FROM_JOB", 0x01000000)
    for create_flags in (with_breakaway, no_win):
        try:
            r = subprocess.run(
                ["powershell.exe", "-NoProfile", "-NonInteractive", "-WindowStyle", "Hidden", "-Command", ps_script],
                env=env,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=8.0,
                creationflags=create_flags,
            )
            if r.returncode == 0:
                return True
            break
        except OSError:
            continue
        except Exception:
            break
    return False


def _cubic_bezier_point(
    p0: tuple[float, float],
    p1: tuple[float, float],
    p2: tuple[float, float],
    p3: tuple[float, float],
    s: float,
) -> tuple[float, float]:
    inv = 1.0 - s
    b0 = inv * inv * inv
    b1 = 3.0 * inv * inv * s
    b2 = 3.0 * inv * s * s
    b3 = s * s * s
    return (
        b0 * p0[0] + b1 * p1[0] + b2 * p2[0] + b3 * p3[0],
        b0 * p0[1] + b1 * p1[1] + b2 * p2[1] + b3 * p3[1],
    )


class PlayfastSelfProtectionError(RuntimeError):
    """Raised when local MiniSkydive attempts to interact with Playfast's own windows or process."""


def _is_playfast_proc_name(proc_name: str | None) -> bool:
    low = (proc_name or "").strip().lower()
    return low in ("playfast.exe", "playfast")


def _is_playfast_target_query(raw: str | None) -> bool:
    low = (raw or "").strip().strip('"').strip("'").lower()
    if not low:
        return False
    base = os.path.basename(low.replace("\\", "/"))
    return (
        base in ("playfast", "playfast.exe", "playfastservice", "playfastservice.exe")
        or low in ("playfast", "playfast.exe", "playfast 远程桌面")
        or "playfast.exe" in low
    )


def _is_playfast_hwnd(u32: Any, k32: Any, hwnd_raw: Any) -> bool:
    hwnd = int(hwnd_raw or 0)
    if not hwnd:
        return False
    GA_ROOT = 2
    root = int(u32.GetAncestor(hwnd, GA_ROOT) or 0) or hwnd
    pid = wt.DWORD(0)
    u32.GetWindowThreadProcessId(root, ctypes.byref(pid))
    if _is_playfast_proc_name(_lookup_pid_exe_name(k32, int(pid.value))):
        return True
    if root != hwnd:
        cpid = wt.DWORD(0)
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(cpid))
        if cpid.value != pid.value and _is_playfast_proc_name(_lookup_pid_exe_name(k32, int(cpid.value))):
            return True
    return False


def is_point_on_playfast_window(px: int, py: int) -> bool:
    if sys.platform != "win32":
        return False
    try:
        u32, k32, _, _, _ = _get_win32_probe_dlls()
        hit = u32.WindowFromPoint(wt.POINT(int(px), int(py)))
        return _is_playfast_hwnd(u32, k32, hit)
    except Exception:
        return False


def is_foreground_playfast_window() -> bool:
    if sys.platform != "win32":
        return False
    try:
        u32, k32, _, _, _ = _get_win32_probe_dlls()
        fg = u32.GetForegroundWindow()
        return _is_playfast_hwnd(u32, k32, fg)
    except Exception:
        return False


def create_playfast_windows_executor(
    *,
    input_proxy: Any,
    display_target: str,
    click_hover_ms: int = 26,
    click_hold_ms: int = 39,
    protect_self: bool = False,
) -> Any:
    """Create a `WindowsExecutor` subclass with Stateful Apex Pro-Gamer mouse kinematics & SYSTEM proxy."""
    import skydive_agent.actions.windows_executor as win_exec_mod
    from skydive_agent.actions.windows_executor import (
        MOUSEEVENTF_ABSOLUTE,
        MOUSEEVENTF_HWHEEL,
        MOUSEEVENTF_LEFTDOWN,
        MOUSEEVENTF_LEFTUP,
        MOUSEEVENTF_MIDDLEDOWN,
        MOUSEEVENTF_MIDDLEUP,
        MOUSEEVENTF_MOVE,
        MOUSEEVENTF_RIGHTDOWN,
        MOUSEEVENTF_RIGHTUP,
        MOUSEEVENTF_VIRTUALDESK,
        MOUSEEVENTF_WHEEL,
        WHEEL_DELTA,
        WindowsExecutor,
        WindowsUIPIError,
        enable_windows_dpi_awareness,
        get_windows_virtual_bounds,
        list_windows_displays,
        map_windows_coords,
        normalize_to_win32_absolute,
        scroll_pixels_to_ticks,
    )

    move_abs_flags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK
    mouse_down_or_wheel_flags = (
        MOUSEEVENTF_LEFTDOWN
        | MOUSEEVENTF_RIGHTDOWN
        | MOUSEEVENTF_MIDDLEDOWN
        | 0x0080  # MOUSEEVENTF_XDOWN
        | MOUSEEVENTF_WHEEL
        | MOUSEEVENTF_HWHEEL
    )
    button_flag_map = {
        "left": (MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP),
        "right": (MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP),
        "middle": (MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP),
    }

    def _norm_btn(raw_btn: Any) -> str:
        b = str(raw_btn or "left").strip().lower()
        return b if b in button_flag_map else "left"

    class _PlayfastWindowsExecutor(WindowsExecutor):
        def __init__(self, *ex_args: Any, hover_ms: int = 26, hold_ms: int = 39, **ex_kwargs: Any) -> None:
            super().__init__(*ex_args, **ex_kwargs)
            self.click_hover_ms = max(0, int(hover_ms))
            self.click_hold_ms = max(0, int(hold_ms))
            self._last_cursor_xy: tuple[int, int] | None = None
            self._arrived_os_xy: tuple[int, int] | None = None
            self._last_key_up_at: float = 0.0
            self._last_click_up_at: float = 0.0
            self._last_click_xy: tuple[int, int] | None = None
            self._held_lock = threading.Lock()
            self._held_buttons: list[str] = []
            self._abort_gen: int = 0
            self._tls = threading.local()
            self._real_os_cursor: bool = (input_proxy is None) or bool(getattr(input_proxy, "updates_os_cursor", False))

        def _aborted(self) -> bool:
            gen0 = getattr(self._tls, "abort_gen0", None)
            return gen0 is not None and self._abort_gen != gen0

        def held_buttons_snapshot(self) -> tuple[str, ...]:
            with self._held_lock:
                return tuple(self._held_buttons)

        def _mark_held(self, btn: str) -> None:
            with self._held_lock:
                if btn not in self._held_buttons:
                    self._held_buttons.append(btn)

        def _unmark_held(self, btn: str) -> bool:
            with self._held_lock:
                if btn in self._held_buttons:
                    self._held_buttons.remove(btn)
                    return True
                return False

        def release_all_held_buttons(self) -> int:
            """Guarantee every button pressed via `mouse_down` is cleanly released (anti-stuck safety)."""
            with self._held_lock:
                self._abort_gen += 1
                to_release = list(reversed(self._held_buttons))
                self._held_buttons.clear()
            released = 0
            for btn in to_release:
                _, up_f = button_flag_map[btn]
                try:
                    self._dispatch_raw([self._mouse_input(up_f)])
                    released += 1
                except Exception:
                    pass
            return released

        def _dispatch_raw(self, batch: list[Any]) -> None:
            if not batch or sys.platform != "win32":
                return
            if protect_self:
                for it in batch:
                    itype = int(getattr(it, "type", -1))
                    if itype == 1:  # INPUT_KEYBOARD
                        kflags = int(getattr(it.u.ki, "dwFlags", 0))
                        # Never block KEYEVENTF_KEYUP (0x0002) release events so held modifiers cannot get stuck.
                        if (kflags & 0x0002) == 0 and is_foreground_playfast_window():
                            raise PlayfastSelfProtectionError(
                                "Blocked: foreground window belongs to Playfast (self-protection)."
                            )
                    elif itype == 0:  # INPUT_MOUSE
                        mflags = int(getattr(it.u.mi, "dwFlags", 0))
                        # Never block pure `*UP` release events so held buttons can always be released cleanly.
                        if bool(mflags & mouse_down_or_wheel_flags):
                            cur = read_os_cursor_pos() or self._last_cursor_xy
                            if cur is not None and is_point_on_playfast_window(cur[0], cur[1]):
                                raise PlayfastSelfProtectionError(
                                    "Blocked: target point belongs to Playfast window (self-protection)."
                                )
            if input_proxy is not None:
                has_esc = any(
                    int(getattr(it, "type", -1)) == 1 and (int(getattr(it.u.ki, "wVk", 0)) & 0xFFFF) == 0x1B
                    for it in batch
                )
                if has_esc:
                    win_exec_mod._LAST_SYNTHETIC_ESC_AT = time.monotonic()
                input_proxy.send_inputs(batch)
                if has_esc:
                    win_exec_mod._LAST_SYNTHETIC_ESC_AT = time.monotonic()
            else:
                super()._send_inputs(batch)

        def _send_inputs(self, items: list[Any]) -> None:
            self._dispatch_raw(items)

        def _emit_abs_move(self, px: int, py: int, vbounds: tuple[int, int, int, int]) -> None:
            ax, ay = normalize_to_win32_absolute(int(px), int(py), vbounds)
            self._dispatch_raw([self._mouse_input(move_abs_flags, ax, ay)])
            self._last_cursor_xy = (int(px), int(py))
            self._arrived_os_xy = read_os_cursor_pos()

        def _ensure_exact_cursor(
            self,
            px: int,
            py: int,
            vbounds: tuple[int, int, int, int],
            *,
            max_snap_dist: float | None = None,
        ) -> None:
            if not self._real_os_cursor or self._last_cursor_xy is None:
                return
            cur = read_os_cursor_pos()
            if cur is None or cur == (int(px), int(py)):
                return
            # Tolerate 1px Win32 65535 integer quantization if cursor has not moved since arrival.
            if (
                self._arrived_os_xy is not None
                and cur == self._arrived_os_xy
                and abs(cur[0] - int(px)) <= 1
                and abs(cur[1] - int(py)) <= 1
            ):
                return
            if max_snap_dist is not None and math.hypot(cur[0] - px, cur[1] - py) > max_snap_dist:
                # Local user physically took over and moved the mouse far away during a hold/drag;
                # release button in-place rather than yanking the user's cursor back.
                return
            if self._aborted():
                return
            self._emit_abs_move(int(px), int(py), vbounds)

        def _current_cursor_start(self, fallback_x: int, fallback_y: int) -> tuple[int, int]:
            os_pos = read_os_cursor_pos()
            if os_pos is not None:
                return os_pos
            if self._last_cursor_xy is not None:
                return self._last_cursor_xy
            return int(fallback_x), int(fallback_y)

        def _glide_cursor_to(
            self,
            dst_x: int,
            dst_y: int,
            vbounds: tuple[int, int, int, int],
            *,
            break_drag_threshold: bool = False,
            start_override: tuple[int, int] | None = None,
        ) -> None:
            """Glide cursor from exact current position to exact `(dst_x, dst_y)` with zero endpoint drift."""
            tx, ty = int(dst_x), int(dst_y)
            sx, sy = start_override if start_override is not None else self._current_cursor_start(tx, ty)
            vx = float(tx - sx)
            vy = float(ty - sy)
            dist = math.hypot(vx, vy)

            if dist < 1.5:
                if (sx, sy) != (tx, ty):
                    self._emit_abs_move(tx, ty, vbounds)
                else:
                    self._last_cursor_xy = (tx, ty)
                    self._arrived_os_xy = (sx, sy)
                return

            if dist < 10.0:
                mx = int(round(sx + vx * 0.55))
                my = int(round(sy + vy * 0.55))
                if (mx, my) != (sx, sy) and (mx, my) != (tx, ty):
                    self._emit_abs_move(mx, my, vbounds)
                    _hr_sleep_ms(_jitter_ms(7.0, 1.5, 5.0, 10.0))
                self._emit_abs_move(tx, ty, vbounds)
                return

            if break_drag_threshold:
                base_ms = 68.0 + 16.5 * math.log2(1.0 + dist / 18.0)
                dur_ms = _jitter_ms(base_ms, base_ms * 0.08, 92.0, 168.0)
            else:
                base_ms = 26.0 + 13.5 * math.log2(1.0 + dist / 16.0)
                dur_ms = _jitter_ms(base_ms, base_ms * 0.09, 34.0, 135.0)

            nx, ny = -vy / dist, vx / dist
            arc = min(24.0, dist * random.uniform(0.02, 0.055)) * random.choice((-1.0, 1.0))
            p0 = (float(sx), float(sy))
            p3 = (float(tx), float(ty))
            p1 = (sx + vx * 0.28 + nx * arc, sy + vy * 0.28 + ny * arc)
            p2 = (sx + vx * 0.72 + nx * arc * 0.65, sy + vy * 0.72 + ny * arc * 0.65)
            tremor_amp = min(0.75, dist * 0.0035)
            tremor_freq = random.uniform(1.5, 2.8) * math.pi
            tremor_phase = random.uniform(0.0, math.pi * 2.0)

            step_slice_ms = 5.5
            dur_s = dur_ms / 1000.0
            t0 = time.perf_counter()
            last_sent = (sx, sy)

            while True:
                if self._aborted():
                    return
                elapsed = time.perf_counter() - t0
                u = elapsed / dur_s if dur_s > 0.0 else 1.0
                if u >= 1.0:
                    break

                if break_drag_threshold:
                    smooth = u * u * (3.0 - 2.0 * u)
                    out_pow = 1.0 - ((1.0 - u) ** 2.15)
                    s = 0.58 * smooth + 0.42 * out_pow
                else:
                    s = 1.0 - ((1.0 - u) ** 2.6)

                bx, by = _cubic_bezier_point(p0, p1, p2, p3, s)
                envelope = math.sin(math.pi * s)
                tremor = tremor_amp * envelope * math.sin(tremor_freq * s + tremor_phase)
                ix = int(round(bx + nx * tremor))
                iy = int(round(by + ny * tremor))

                if (ix, iy) != last_sent and (ix, iy) != (tx, ty):
                    self._emit_abs_move(ix, iy, vbounds)
                    last_sent = (ix, iy)

                rem_ms = (dur_s - (time.perf_counter() - t0)) * 1000.0
                if rem_ms <= 1.2:
                    break
                _hr_sleep_ms(min(step_slice_ms, rem_ms))

            if last_sent != (tx, ty):
                self._emit_abs_move(tx, ty, vbounds)

        def _execute_polyline_hold_drag(
            self,
            pts: list[tuple[float, float]],
            vbounds: tuple[int, int, int, int],
            *,
            btn: str = "left",
            exact_waypoints: list[tuple[int, int]] | None = None,
        ) -> None:
            """5-stage continuous multi-waypoint hold-drag (`stroke` / canvas `circle` / `ellipse` / multi-point `drag`)."""
            if len(pts) < 2:
                return
            down_f, up_f = button_flag_map[_norm_btn(btn)]
            start_x, start_y = int(round(pts[0][0])), int(round(pts[0][1]))
            end_x, end_y = int(round(pts[-1][0])), int(round(pts[-1][1]))

            # Stage 1: Glide smoothly from current cursor into exact start point & hover settle
            self._glide_cursor_to(start_x, start_y, vbounds)
            _hr_sleep_ms(_jitter_ms(24.0, 3.5, 18.0, 32.0))

            # Build cumulative arc-length table for smooth real-time path interpolation
            cum_len: list[float] = [0.0]
            total_len = 0.0
            for i in range(1, len(pts)):
                seg = math.hypot(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1])
                total_len += seg
                cum_len.append(total_len)

            # Map intermediate explicit waypoints to their nearest arc-length milestone so sharp corners
            # (e.g. pattern-lock dots or intermediate slot targets) are never shaved off between 5.5ms slices.
            wp_milestones: list[tuple[float, int, int]] = []
            if exact_waypoints and len(exact_waypoints) >= 3 and total_len >= 1.5:
                search_from = 0
                for wx, wy in exact_waypoints[1:-1]:
                    best_i = min(
                        range(search_from, len(pts)),
                        key=lambda k: (pts[k][0] - wx) ** 2 + (pts[k][1] - wy) ** 2,
                    )
                    search_from = best_i
                    wp_milestones.append((cum_len[best_i], int(wx), int(wy)))

            # Stage 2: Press & stationary grab hold
            if self._aborted():
                return
            self._ensure_exact_cursor(start_x, start_y, vbounds)
            if self._aborted():
                return
            self._dispatch_raw([self._mouse_input(down_f)])
            try:
                _hr_sleep_ms(_jitter_ms(48.0, 5.5, 38.0, 62.0))
                # Stage 3: Continuous time-paced traversal passing through every waypoint
                if total_len >= 1.5 and not self._aborted():
                    base_ms = 82.0 + 18.5 * math.log2(1.0 + total_len / 20.0)
                    dur_ms = _jitter_ms(base_ms, base_ms * 0.08, 105.0, 320.0)
                    dur_s = dur_ms / 1000.0
                    step_slice_ms = 5.5
                    t0 = time.perf_counter()
                    last_sent = (start_x, start_y)
                    wp_cursor = 0

                    while True:
                        if self._aborted():
                            break
                        elapsed = time.perf_counter() - t0
                        u = elapsed / dur_s if dur_s > 0.0 else 1.0
                        if u >= 1.0:
                            break
                        smooth = u * u * (3.0 - 2.0 * u)
                        s = 0.45 * smooth + 0.55 * u
                        target_d = s * total_len
                        while wp_cursor < len(wp_milestones) and target_d >= wp_milestones[wp_cursor][0]:
                            _, mwx, mwy = wp_milestones[wp_cursor]
                            wp_cursor += 1
                            if (mwx, mwy) != last_sent:
                                self._emit_abs_move(mwx, mwy, vbounds)
                                last_sent = (mwx, mwy)
                        idx = max(1, min(len(cum_len) - 1, bisect_left(cum_len, target_d)))
                        d0, d1 = cum_len[idx - 1], cum_len[idx]
                        frac = (target_d - d0) / (d1 - d0) if d1 > d0 else 1.0
                        ix = int(round(pts[idx - 1][0] + (pts[idx][0] - pts[idx - 1][0]) * frac))
                        iy = int(round(pts[idx - 1][1] + (pts[idx][1] - pts[idx - 1][1]) * frac))
                        if (ix, iy) != last_sent:
                            self._emit_abs_move(ix, iy, vbounds)
                            last_sent = (ix, iy)
                        rem_ms = (dur_s - (time.perf_counter() - t0)) * 1000.0
                        if rem_ms <= 1.2:
                            break
                        _hr_sleep_ms(min(step_slice_ms, rem_ms))

                    while wp_cursor < len(wp_milestones):
                        _, mwx, mwy = wp_milestones[wp_cursor]
                        wp_cursor += 1
                        if (mwx, mwy) != last_sent:
                            self._emit_abs_move(mwx, mwy, vbounds)
                            last_sent = (mwx, mwy)
                    if last_sent != (end_x, end_y):
                        self._emit_abs_move(end_x, end_y, vbounds)
                elif (start_x, start_y) != (end_x, end_y):
                    self._emit_abs_move(end_x, end_y, vbounds)

                # Stage 4: Stationary drop hold at exact endpoint
                _hr_sleep_ms(_jitter_ms(46.0, 5.5, 36.0, 58.0))
            finally:
                # Stage 5: Guaranteed button release
                self._ensure_exact_cursor(end_x, end_y, vbounds, max_snap_dist=48.0)
                self._dispatch_raw([self._mouse_input(up_f)])
            _hr_sleep_ms(_jitter_ms(18.0, 2.5, 14.0, 23.0))

        def _exec_win32_sync(self, cmd: Any, frame: Any) -> None:
            with self._held_lock:
                self._tls.abort_gen0 = self._abort_gen
            try:
                self._exec_win32_sync_impl(cmd, frame)
            finally:
                self._tls.abort_gen0 = None

        def _exec_win32_sync_impl(self, cmd: Any, frame: Any) -> None:
            verb = cmd.verb.lower()
            # Keyboard actions use instance-local UIPI guard (no module-global overwrite) + Playfast focus guard.
            if verb in ("type", "press", "hotkey"):
                if protect_self and is_foreground_playfast_window():
                    raise PlayfastSelfProtectionError(
                        "Blocked: foreground window belongs to Playfast (self-protection)."
                    )
                if input_proxy is None:
                    allowed, reason = win_exec_mod.check_windows_uipi_target(None, None)
                    if not allowed:
                        raise WindowsUIPIError(reason)
                if verb == "type":
                    text = str(cmd.args.get("text", ""))
                    events = self._unicode_inputs(text)
                    for idx in range(0, len(events), 64):
                        if self._aborted():
                            return
                        self._send_inputs(events[idx : idx + 64])
                        if idx + 64 < len(events):
                            time.sleep(0.008)
                    return
                raw_keys = [str(k).strip() for k in cmd.args.get("keys", []) if str(k).strip()]
                if not raw_keys:
                    return
                in_combo = len(raw_keys) >= 2
                vks: list[int] = []
                for k in raw_keys:
                    vk = win_exec_mod.resolve_windows_vk(k, in_combo=in_combo)
                    if vk is not None:
                        vks.append(vk)
                if not vks and len(raw_keys) != 1:
                    return
                if self._last_key_up_at > 0.0:
                    elapsed_key_ms = (time.perf_counter() - self._last_key_up_at) * 1000.0
                    target_gap_ms = _jitter_ms(52.0, 6.5, 42.0, 68.0)
                    if elapsed_key_ms < target_gap_ms:
                        _hr_sleep_ms(target_gap_ms - elapsed_key_ms)
                if not vks and len(raw_keys) == 1:
                    self._send_inputs(self._unicode_inputs(raw_keys[0]))
                    self._last_key_up_at = time.perf_counter()
                    return
                pressed: list[int] = []
                try:
                    if len(vks) == 1:
                        self._send_inputs([self._vk_input(vks[0], up=False)])
                        pressed.append(vks[0])
                        _hr_sleep_ms(_jitter_ms(38.0, 5.0, 30.0, 50.0))
                    else:
                        for idx, vk in enumerate(vks):
                            if idx > 0:
                                _hr_sleep_ms(_jitter_ms(14.0, 2.5, 10.0, 20.0))
                            self._send_inputs([self._vk_input(vk, up=False)])
                            pressed.append(vk)
                        _hr_sleep_ms(_jitter_ms(36.0, 4.5, 28.0, 48.0))
                finally:
                    for idx, vk in enumerate(reversed(pressed)):
                        if idx > 0:
                            _hr_sleep_ms(_jitter_ms(8.0, 1.5, 5.0, 12.0))
                        try:
                            self._send_inputs([self._vk_input(vk, up=True)])
                        except Exception:
                            pass
                    if pressed:
                        self._last_key_up_at = time.perf_counter()
                return

            enable_windows_dpi_awareness()
            pbounds = self._resolve_target_bounds(frame)
            if frame and frame.display_id and frame.display_bounds:
                if not any(
                    str(m["id"]) == str(frame.display_id)
                    and (m["left"], m["top"], m["width"], m["height"]) == pbounds
                    for m in list_windows_displays()
                ):
                    raise RuntimeError("display_mismatch")
            vbounds = get_windows_virtual_bounds()

            def _pt(rx: Any, ry: Any) -> tuple[int, int]:
                return map_windows_coords(rx, ry, frame=frame, primary_bounds=pbounds, coord_space=self.coord_space)

            def _guard_self_point(tx: int | None = None, ty: int | None = None) -> None:
                if not protect_self:
                    return
                if tx is not None and ty is not None and is_point_on_playfast_window(tx, ty):
                    raise PlayfastSelfProtectionError(
                        "Blocked: target point belongs to Playfast window (self-protection)."
                    )

            def _guard_self_path(points: list[tuple[float, float]]) -> None:
                if not protect_self or not points:
                    return
                n = len(points)
                step = max(1, n // 8)
                indices = set(range(0, n, step))
                indices.add(n - 1)
                for idx in sorted(indices):
                    _guard_self_point(int(round(points[idx][0])), int(round(points[idx][1])))

            def _guard_uipi(tx: int | None = None, ty: int | None = None) -> None:
                _guard_self_point(tx, ty)
                if input_proxy is None:
                    allowed, reason = win_exec_mod.check_windows_uipi_target(tx, ty)
                    if not allowed:
                        raise WindowsUIPIError(reason)

            if verb == "move":
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                _guard_self_point(px, py)
                actively_dragging = bool(self.held_buttons_snapshot())
                self._glide_cursor_to(px, py, vbounds, break_drag_threshold=actively_dragging)
                if actively_dragging:
                    # While holding a mouse button (`mouse_down` -> `move`), settle so hover-expand / drag preview triggers.
                    _hr_sleep_ms(_jitter_ms(42.0, 5.0, 32.0, 54.0))
                hold_hover = float(cmd.args.get("ms", 0) or 0)
                if hold_hover > 0:
                    _hr_sleep_ms(min(10000.0, hold_hover))
                return

            if verb in ("click", "right_click", "double_click", "long_press"):
                self.release_all_held_buttons()
                with self._held_lock:
                    self._tls.abort_gen0 = self._abort_gen
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                _guard_uipi(px, py)
                self._glide_cursor_to(px, py, vbounds)
                if self._aborted():
                    return
                if self.click_hover_ms > 0:
                    base_hover = float(self.click_hover_ms)
                    _hr_sleep_ms(
                        _jitter_ms(base_hover, max(1.0, base_hover * 0.14), max(1.0, base_hover * 0.72), base_hover * 1.35)
                    )
                if self._aborted():
                    return
                # Keep a 78-122ms rebound interval between consecutive single clicks at the same <=3px spot
                # so games/UI frameworks do not swallow rapid taps; `double_click` is excluded and uses its 55ms cadence.
                if (
                    verb in ("click", "right_click")
                    and (self.click_hover_ms > 0 or self.click_hold_ms > 0)
                    and self._last_click_xy is not None
                    and self._last_click_up_at > 0.0
                    and math.hypot(px - self._last_click_xy[0], py - self._last_click_xy[1]) <= 3.0
                ):
                    elapsed_click_ms = (time.perf_counter() - self._last_click_up_at) * 1000.0
                    min_rebound_ms = _jitter_ms(96.0, 11.0, 78.0, 122.0)
                    if elapsed_click_ms < min_rebound_ms:
                        _hr_sleep_ms(min_rebound_ms - elapsed_click_ms)
                if self._aborted():
                    return
                btn = "right" if verb == "right_click" else _norm_btn(cmd.args.get("button", "left"))
                down_f, up_f = button_flag_map[btn]

                raw_ms = cmd.args.get("ms")
                if verb == "long_press" or (raw_ms is not None and float(raw_ms) > 0):
                    hold_ms = max(40.0, min(10000.0, float(raw_ms if raw_ms is not None else 550.0)))
                    self._ensure_exact_cursor(px, py, vbounds)
                    if self._aborted():
                        return
                    self._dispatch_raw([self._mouse_input(down_f)])
                    try:
                        _hr_sleep_ms(hold_ms * random.uniform(0.97, 1.03))
                    finally:
                        self._ensure_exact_cursor(
                            px, py, vbounds, max_snap_dist=32.0 if hold_ms >= 250.0 else None
                        )
                        self._dispatch_raw([self._mouse_input(up_f)])
                        self._last_click_up_at = time.perf_counter()
                        self._last_click_xy = (px, py)
                    _hr_sleep_ms(_jitter_ms(16.0, 2.0, 12.0, 22.0))
                    return

                clicks = 2 if verb == "double_click" else max(1, min(10, int(cmd.args.get("count", 1))))
                for idx in range(clicks):
                    if self._aborted():
                        return
                    if idx > 0:
                        _hr_sleep_ms(_jitter_ms(55.0, 6.0, 44.0, 72.0))
                    if self._aborted():
                        return
                    self._ensure_exact_cursor(px, py, vbounds)
                    if self._aborted():
                        return
                    self._dispatch_raw([self._mouse_input(down_f)])
                    try:
                        if self.click_hold_ms > 0:
                            base_hold = float(self.click_hold_ms) if idx == 0 else max(1.0, float(self.click_hold_ms) * 0.9)
                            hold_slice = _jitter_ms(
                                base_hold, max(1.0, base_hold * 0.13), max(1.0, base_hold * 0.75), base_hold * 1.33
                            )
                            _hr_sleep_ms(hold_slice)
                    finally:
                        self._ensure_exact_cursor(px, py, vbounds)
                        self._dispatch_raw([self._mouse_input(up_f)])
                        self._last_click_up_at = time.perf_counter()
                        self._last_click_xy = (px, py)
                return

            if verb == "mouse_down":
                btn = _norm_btn(cmd.args.get("button", "left"))
                down_f, up_f = button_flag_map[btn]
                if self._unmark_held(btn):
                    self._dispatch_raw([self._mouse_input(up_f)])
                    _hr_sleep_ms(12.0)
                if "x" in cmd.args and "y" in cmd.args:
                    px, py = _pt(cmd.args["x"], cmd.args["y"])
                    _guard_uipi(px, py)
                    self._glide_cursor_to(px, py, vbounds)
                    if self._aborted():
                        return
                    _hr_sleep_ms(_jitter_ms(24.0, 3.5, 18.0, 32.0))
                    if self._aborted():
                        return
                    self._ensure_exact_cursor(px, py, vbounds)
                else:
                    cur = read_os_cursor_pos() or self._last_cursor_xy
                    _guard_uipi(cur[0] if cur else None, cur[1] if cur else None)
                if self._aborted():
                    return
                with self._held_lock:
                    if self._aborted():
                        return
                    self._dispatch_raw([self._mouse_input(down_f)])
                    if btn not in self._held_buttons:
                        self._held_buttons.append(btn)
                _hr_sleep_ms(_jitter_ms(22.0, 3.0, 16.0, 30.0))
                return

            if verb == "mouse_up":
                explicit_btn = cmd.args.get("button")
                if explicit_btn is not None:
                    release_btns = [_norm_btn(explicit_btn)]
                else:
                    held_now = list(reversed(self.held_buttons_snapshot()))
                    release_btns = held_now if held_now else ["left"]

                if "x" in cmd.args and "y" in cmd.args:
                    try:
                        px, py = _pt(cmd.args["x"], cmd.args["y"])
                        _guard_uipi(px, py)
                        sx, sy = self._current_cursor_start(px, py)
                        if math.hypot(px - sx, py - sy) >= 1.5:
                            self._glide_cursor_to(px, py, vbounds, break_drag_threshold=True)
                            _hr_sleep_ms(_jitter_ms(48.0, 6.0, 38.0, 64.0))
                        else:
                            if (sx, sy) != (px, py):
                                self._emit_abs_move(px, py, vbounds)
                            else:
                                self._last_cursor_xy = (px, py)
                                self._arrived_os_xy = (sx, sy)
                            _hr_sleep_ms(_jitter_ms(16.0, 2.5, 12.0, 22.0))
                    except Exception:
                        # Always release held buttons in-place before propagating move/guard errors.
                        for b in release_btns:
                            _, up_f = button_flag_map[b]
                            try:
                                self._dispatch_raw([self._mouse_input(up_f)])
                                self._unmark_held(b)
                            except Exception:
                                pass
                        raise
                    self._ensure_exact_cursor(px, py, vbounds)

                for b in release_btns:
                    _, up_f = button_flag_map[b]
                    self._dispatch_raw([self._mouse_input(up_f)])
                    self._unmark_held(b)
                _hr_sleep_ms(_jitter_ms(16.0, 2.0, 12.0, 22.0))
                return

            if verb == "drag":
                self.release_all_held_buttons()
                with self._held_lock:
                    self._tls.abort_gen0 = self._abort_gen
                btn = _norm_btn(cmd.args.get("button", "left"))
                down_f, up_f = button_flag_map[btn]
                raw_points = cmd.args.get("points")
                if isinstance(raw_points, list) and len(raw_points) >= 3:
                    from skydive_agent.actions.executor import _catmull_rom_smooth

                    mapped_wps = [_pt(p[0], p[1]) for p in raw_points if isinstance(p, (list, tuple)) and len(p) >= 2]
                    if len(mapped_wps) >= 2:
                        _guard_uipi(mapped_wps[0][0], mapped_wps[0][1])
                        for wx, wy in mapped_wps[1:]:
                            _guard_self_point(wx, wy)
                        smooth_pts = _catmull_rom_smooth([(float(a), float(b)) for a, b in mapped_wps])
                        smooth_pts[0] = (float(mapped_wps[0][0]), float(mapped_wps[0][1]))
                        smooth_pts[-1] = (float(mapped_wps[-1][0]), float(mapped_wps[-1][1]))
                        _guard_self_path(smooth_pts)
                        self._execute_polyline_hold_drag(smooth_pts, vbounds, btn=btn, exact_waypoints=mapped_wps)
                        return

                x1, y1 = _pt(cmd.args["x1"], cmd.args["y1"])
                x2, y2 = _pt(cmd.args["x2"], cmd.args["y2"])
                _guard_uipi(x1, y1)
                _guard_self_point((x1 + x2) // 2, (y1 + y2) // 2)
                _guard_self_point(x2, y2)
                self._glide_cursor_to(x1, y1, vbounds)
                if self._aborted():
                    return
                _hr_sleep_ms(_jitter_ms(26.0, 3.8, 20.0, 35.0))
                if self._aborted():
                    return
                self._ensure_exact_cursor(x1, y1, vbounds)
                if self._aborted():
                    return
                self._dispatch_raw([self._mouse_input(down_f)])
                try:
                    _hr_sleep_ms(_jitter_ms(52.0, 6.0, 42.0, 68.0))
                    if self._aborted():
                        return
                    if self._real_os_cursor:
                        cur_mid = read_os_cursor_pos()
                        if cur_mid is not None and math.hypot(cur_mid[0] - x1, cur_mid[1] - y1) > 48.0:
                            return
                    self._glide_cursor_to(
                        x2,
                        y2,
                        vbounds,
                        break_drag_threshold=True,
                        start_override=(x1, y1),
                    )
                    _hr_sleep_ms(_jitter_ms(55.0, 6.5, 45.0, 72.0))
                finally:
                    self._ensure_exact_cursor(x2, y2, vbounds, max_snap_dist=48.0)
                    self._dispatch_raw([self._mouse_input(up_f)])
                _hr_sleep_ms(_jitter_ms(19.0, 2.5, 15.0, 25.0))
                return

            if verb in ("stroke", "circle", "ellipse"):
                self.release_all_held_buttons()
                with self._held_lock:
                    self._tls.abort_gen0 = self._abort_gen
                from skydive_agent.actions.executor import _catmull_rom_smooth

                pts: list[tuple[float, float]] = []
                exact_wps: list[tuple[int, int]] | None = None
                if verb == "stroke":
                    raw_pts = [_pt(p[0], p[1]) for p in cmd.args.get("points", []) if len(p) >= 2]
                    if len(raw_pts) >= 2:
                        exact_wps = raw_pts
                        pts = _catmull_rom_smooth([(float(a), float(b)) for a, b in raw_pts])
                        pts[0] = (float(raw_pts[0][0]), float(raw_pts[0][1]))
                        pts[-1] = (float(raw_pts[-1][0]), float(raw_pts[-1][1]))
                elif verb == "circle":
                    cx, cy = _pt(cmd.args["cx"], cmd.args["cy"])
                    rx_pt, _ = _pt(float(cmd.args["cx"]) + float(cmd.args["r"]), cmd.args["cy"])
                    r = max(2.0, abs(float(rx_pt - cx)))
                    segs = max(16, min(64, int(cmd.args.get("segments", 36))))
                    pts = [
                        (cx + r * math.cos(2.0 * math.pi * i / segs), cy + r * math.sin(2.0 * math.pi * i / segs))
                        for i in range(segs + 1)
                    ]
                    pts[-1] = pts[0]
                elif verb == "ellipse":
                    cx, cy = _pt(cmd.args["cx"], cmd.args["cy"])
                    rx_pt, _ = _pt(float(cmd.args["cx"]) + float(cmd.args["rx"]), cmd.args["cy"])
                    _, ry_pt = _pt(cmd.args["cx"], float(cmd.args["cy"]) + float(cmd.args["ry"]))
                    rx, ry = max(2.0, abs(float(rx_pt - cx))), max(2.0, abs(float(ry_pt - cy)))
                    rad = math.radians(float(cmd.args.get("angle", 0.0)))
                    ca, sa = math.cos(rad), math.sin(rad)
                    segs = max(16, min(64, int(cmd.args.get("segments", 36))))
                    for i in range(segs + 1):
                        th = 2.0 * math.pi * i / segs
                        lx, ly = rx * math.cos(th), ry * math.sin(th)
                        pts.append((cx + lx * ca - ly * sa, cy + lx * sa + ly * ca))
                    if pts:
                        pts[-1] = pts[0]

                if len(pts) >= 2:
                    _guard_uipi(int(round(pts[0][0])), int(round(pts[0][1])))
                    if exact_wps:
                        for wx, wy in exact_wps[1:]:
                            _guard_self_point(wx, wy)
                    _guard_self_path(pts)
                    self._execute_polyline_hold_drag(pts, vbounds, btn="left", exact_waypoints=exact_wps)
                return

            if verb == "scroll":
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                _guard_uipi(px, py)
                self._glide_cursor_to(px, py, vbounds)
                if self._aborted():
                    return
                _hr_sleep_ms(_jitter_ms(19.0, 2.5, 14.0, 25.0))
                if self._aborted():
                    return
                self._ensure_exact_cursor(px, py, vbounds)
                if self._aborted():
                    return
                dx = int(cmd.args.get("dx", 0))
                dy = int(cmd.args.get("dy", 0))

                def _emit_wheel_pulses(raw_delta: int, flag: int, sign: int) -> None:
                    total_ticks = scroll_pixels_to_ticks(raw_delta)
                    if total_ticks <= 0:
                        return
                    chunk = max(1, math.ceil(total_ticks / 10))
                    rem = total_ticks
                    first = True
                    while rem > 0:
                        if not first:
                            _hr_sleep_ms(_jitter_ms(22.0, 3.5, 16.0, 30.0))
                        first = False
                        n = min(chunk, rem)
                        rem -= n
                        self._dispatch_raw([self._mouse_input(flag, data=sign * n * WHEEL_DELTA)])

                if dy != 0:
                    _emit_wheel_pulses(dy, MOUSEEVENTF_WHEEL, -1 if dy > 0 else 1)
                if dx != 0:
                    _emit_wheel_pulses(dx, MOUSEEVENTF_HWHEEL, 1 if dx > 0 else -1)
                return

            super()._exec_win32_sync(cmd, frame)

    return _PlayfastWindowsExecutor(
        coord_space="pixel",
        display_target=display_target,
        hover_ms=click_hover_ms,
        hold_ms=click_hold_ms,
    )


class _CURSORINFO(ctypes.Structure):
    _fields_ = [
        ("cbSize", wt.DWORD),
        ("flags", wt.DWORD),
        ("hCursor", wt.HANDLE),
        ("ptScreenPos", wt.POINT),
    ]


class _GUITHREADINFO(ctypes.Structure):
    _fields_ = [
        ("cbSize", wt.DWORD),
        ("flags", wt.DWORD),
        ("hwndActive", wt.HWND),
        ("hwndFocus", wt.HWND),
        ("hwndCapture", wt.HWND),
        ("hwndMenuOwner", wt.HWND),
        ("hwndMoveSize", wt.HWND),
        ("hwndCaret", wt.HWND),
        ("rcCaret", wt.RECT),
    ]


_WIN32_PROBE_LOCK = threading.Lock()
_WIN32_PROBE_DLLS: tuple[Any, Any, Any, Any, Any] | None = None
_ENUM_WINDOWS_PROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM) if sys.platform == "win32" else None
_PID_CACHE_LOCK = threading.Lock()
_PID_EXE_CACHE: dict[int, tuple[int, str]] = {}
_IGNORED_SHELL_PROCS = frozenset({
    "textinputhost.exe",
    "shellexperiencehost.exe",
    "startmenuexperiencehost.exe",
    "searchhost.exe",
    "searchapp.exe",
    "lockapp.exe",
    "systemsettingsbroker.exe",
    "widgets.exe",
})
_IGNORED_WINDOW_TITLES = frozenset({
    "program manager",
    "windows input experience",
    "microsoft text input application",
    "msctfime ui",
    "default ime",
})
_CLASSIC_EDIT_CLASSES = (
    "edit",
    "richedit",
    "richink",
    "scintilla",
    "textbox",
    "consolewindowclass",
)


def _get_win32_probe_dlls() -> tuple[Any, Any, Any, Any, Any]:
    """Lazily initialize 64-bit safe WinDLL instances for sub-millisecond desktop probes."""
    global _WIN32_PROBE_DLLS
    if _WIN32_PROBE_DLLS is not None:
        return _WIN32_PROBE_DLLS
    with _WIN32_PROBE_LOCK:
        if _WIN32_PROBE_DLLS is not None:
            return _WIN32_PROBE_DLLS

        u32 = ctypes.WinDLL("user32", use_last_error=True)
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        a32 = ctypes.WinDLL("advapi32", use_last_error=True)
        imm32 = ctypes.WinDLL("imm32", use_last_error=True)
        try:
            dwm = ctypes.WinDLL("dwmapi", use_last_error=True)
            dwm.DwmGetWindowAttribute.argtypes = [wt.HWND, wt.DWORD, wt.LPVOID, wt.DWORD]
            dwm.DwmGetWindowAttribute.restype = ctypes.c_long
        except Exception:
            dwm = None

        u32.GetForegroundWindow.argtypes = []
        u32.GetForegroundWindow.restype = wt.HWND
        u32.WindowFromPoint.argtypes = [wt.POINT]
        u32.WindowFromPoint.restype = wt.HWND
        u32.GetAncestor.argtypes = [wt.HWND, wt.UINT]
        u32.GetAncestor.restype = wt.HWND
        if _ENUM_WINDOWS_PROC is not None:
            u32.EnumWindows.argtypes = [_ENUM_WINDOWS_PROC, wt.LPARAM]
            u32.EnumWindows.restype = wt.BOOL
        u32.GetCursorPos.argtypes = [ctypes.POINTER(wt.POINT)]
        u32.GetCursorPos.restype = wt.BOOL
        u32.IsWindowVisible.argtypes = [wt.HWND]
        u32.IsWindowVisible.restype = wt.BOOL
        u32.IsIconic.argtypes = [wt.HWND]
        u32.IsIconic.restype = wt.BOOL
        u32.GetWindowTextLengthW.argtypes = [wt.HWND]
        u32.GetWindowTextLengthW.restype = ctypes.c_int
        u32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
        u32.GetWindowTextW.restype = ctypes.c_int
        u32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
        u32.GetClassNameW.restype = ctypes.c_int
        u32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
        u32.GetWindowRect.restype = wt.BOOL
        u32.GetWindowLongW.argtypes = [wt.HWND, ctypes.c_int]
        u32.GetWindowLongW.restype = ctypes.c_long
        u32.GetWindow.argtypes = [wt.HWND, wt.UINT]
        u32.GetWindow.restype = wt.HWND
        u32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
        u32.GetWindowThreadProcessId.restype = wt.DWORD
        u32.GetGUIThreadInfo.argtypes = [wt.DWORD, ctypes.POINTER(_GUITHREADINFO)]
        u32.GetGUIThreadInfo.restype = wt.BOOL
        u32.GetCursorInfo.argtypes = [ctypes.POINTER(_CURSORINFO)]
        u32.GetCursorInfo.restype = wt.BOOL
        u32.LoadCursorW.argtypes = [wt.HINSTANCE, wt.LPCWSTR]
        u32.LoadCursorW.restype = wt.HANDLE
        u32.GetKeyboardLayout.argtypes = [wt.DWORD]
        u32.GetKeyboardLayout.restype = wt.HANDLE
        u32.SendMessageTimeoutW.argtypes = [
            wt.HWND,
            wt.UINT,
            ctypes.c_size_t,
            ctypes.c_ssize_t,
            wt.UINT,
            wt.UINT,
            ctypes.POINTER(ctypes.c_size_t),
        ]
        u32.SendMessageTimeoutW.restype = ctypes.c_ssize_t
        u32.ShowWindow.argtypes = [wt.HWND, ctypes.c_int]
        u32.ShowWindow.restype = wt.BOOL
        u32.BringWindowToTop.argtypes = [wt.HWND]
        u32.BringWindowToTop.restype = wt.BOOL
        u32.SetForegroundWindow.argtypes = [wt.HWND]
        u32.SetForegroundWindow.restype = wt.BOOL
        u32.AttachThreadInput.argtypes = [wt.DWORD, wt.DWORD, wt.BOOL]
        u32.AttachThreadInput.restype = wt.BOOL
        u32.OpenClipboard.argtypes = [wt.HWND]
        u32.OpenClipboard.restype = wt.BOOL
        u32.EmptyClipboard.argtypes = []
        u32.EmptyClipboard.restype = wt.BOOL
        u32.SetClipboardData.argtypes = [wt.UINT, wt.HANDLE]
        u32.SetClipboardData.restype = wt.HANDLE
        u32.CloseClipboard.argtypes = []
        u32.CloseClipboard.restype = wt.BOOL

        k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
        k32.OpenProcess.restype = wt.HANDLE
        k32.CloseHandle.argtypes = [wt.HANDLE]
        k32.CloseHandle.restype = wt.BOOL
        k32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]
        k32.QueryFullProcessImageNameW.restype = wt.BOOL
        k32.GetProcessTimes.argtypes = [
            wt.HANDLE,
            ctypes.POINTER(wt.FILETIME),
            ctypes.POINTER(wt.FILETIME),
            ctypes.POINTER(wt.FILETIME),
            ctypes.POINTER(wt.FILETIME),
        ]
        k32.GetProcessTimes.restype = wt.BOOL
        k32.GetCurrentThreadId.argtypes = []
        k32.GetCurrentThreadId.restype = wt.DWORD
        k32.GlobalAlloc.argtypes = [wt.UINT, ctypes.c_size_t]
        k32.GlobalAlloc.restype = wt.HGLOBAL
        k32.GlobalLock.argtypes = [wt.HGLOBAL]
        k32.GlobalLock.restype = wt.LPVOID
        k32.GlobalUnlock.argtypes = [wt.HGLOBAL]
        k32.GlobalUnlock.restype = wt.BOOL
        k32.GlobalFree.argtypes = [wt.HGLOBAL]
        k32.GlobalFree.restype = wt.HGLOBAL
        k32.GetDriveTypeW.argtypes = [wt.LPCWSTR]
        k32.GetDriveTypeW.restype = wt.UINT

        a32.OpenProcessToken.argtypes = [wt.HANDLE, wt.DWORD, ctypes.POINTER(wt.HANDLE)]
        a32.OpenProcessToken.restype = wt.BOOL
        a32.GetTokenInformation.argtypes = [wt.HANDLE, ctypes.c_int, wt.LPVOID, wt.DWORD, ctypes.POINTER(wt.DWORD)]
        a32.GetTokenInformation.restype = wt.BOOL

        imm32.ImmGetDefaultIMEWnd.argtypes = [wt.HWND]
        imm32.ImmGetDefaultIMEWnd.restype = wt.HWND

        _WIN32_PROBE_DLLS = (u32, k32, a32, imm32, dwm)
        return _WIN32_PROBE_DLLS


def _lookup_pid_exe_name(k32: Any, pid_val: int) -> str | None:
    if pid_val <= 0:
        return None
    hproc = k32.OpenProcess(0x1000, False, pid_val)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not hproc:
        with _PID_CACHE_LOCK:
            _PID_EXE_CACHE.pop(pid_val, None)
        return None
    try:
        creation_ticks = 0
        ct = wt.FILETIME()
        et = wt.FILETIME()
        kt = wt.FILETIME()
        ut = wt.FILETIME()
        if k32.GetProcessTimes(hproc, ctypes.byref(ct), ctypes.byref(et), ctypes.byref(kt), ctypes.byref(ut)):
            creation_ticks = (int(ct.dwHighDateTime) << 32) | int(ct.dwLowDateTime)
        if creation_ticks > 0:
            with _PID_CACHE_LOCK:
                cached = _PID_EXE_CACHE.get(pid_val)
                if cached is not None and cached[0] == creation_ticks:
                    return cached[1]
        pbuf = ctypes.create_unicode_buffer(520)
        psize = wt.DWORD(520)
        if k32.QueryFullProcessImageNameW(hproc, 0, pbuf, ctypes.byref(psize)):
            name = os.path.basename(pbuf.value) or None
            if name and creation_ticks > 0:
                with _PID_CACHE_LOCK:
                    if len(_PID_EXE_CACHE) >= 256:
                        for old_pid in list(_PID_EXE_CACHE.keys())[:128]:
                            _PID_EXE_CACHE.pop(old_pid, None)
                    _PID_EXE_CACHE[pid_val] = (creation_ticks, name)
            return name
    finally:
        k32.CloseHandle(hproc)
    return None


def _is_window_cloaked(dwm: Any, hwnd: int) -> bool:
    if dwm is None:
        return False
    cloaked = wt.DWORD(0)
    hr = dwm.DwmGetWindowAttribute(hwnd, 14, ctypes.byref(cloaked), ctypes.sizeof(cloaked))  # DWMWA_CLOAKED
    return hr == 0 and bool(cloaked.value)


def _enumerate_user_windows(
    u32: Any,
    k32: Any,
    dwm: Any,
    *,
    exclude_hwnd: int = 0,
    limit: int = 6,
    exclude_playfast: bool = False,
) -> list[tuple[int, str, str | None, bool]]:
    """Return top-level visible user windows in Z-order as `(hwnd, title, proc_name, is_minimized)`."""
    results: list[tuple[int, str, str | None, bool]] = []
    enum_proc_type = _ENUM_WINDOWS_PROC or ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    GWL_EXSTYLE = -20
    WS_EX_TOOLWINDOW = 0x00000080
    WS_EX_APPWINDOW = 0x00040000
    GW_OWNER = 4

    @enum_proc_type
    def _cb(hwnd_raw: Any, _lparam: int) -> bool:
        hwnd = int(hwnd_raw or 0)
        if not hwnd or hwnd == exclude_hwnd:
            return True
        if not u32.IsWindowVisible(hwnd):
            return True
        ex_style = int(u32.GetWindowLongW(hwnd, GWL_EXSTYLE))
        if (ex_style & WS_EX_TOOLWINDOW) and not (ex_style & WS_EX_APPWINDOW):
            return True
        if u32.GetWindow(hwnd, GW_OWNER) and not (ex_style & WS_EX_APPWINDOW):
            return True
        tlen = u32.GetWindowTextLengthW(hwnd)
        if tlen <= 0:
            return True
        if _is_window_cloaked(dwm, hwnd):
            return True
        minimized = bool(u32.IsIconic(hwnd))
        if not minimized:
            rc = wt.RECT()
            if u32.GetWindowRect(hwnd, ctypes.byref(rc)):
                if (rc.right - rc.left) < 48 or (rc.bottom - rc.top) < 32:
                    return True
        buf = ctypes.create_unicode_buffer(min(256, tlen + 2))
        u32.GetWindowTextW(hwnd, buf, len(buf))
        title = buf.value.strip()
        if not title or title.lower() in _IGNORED_WINDOW_TITLES:
            return True
        pid = wt.DWORD(0)
        u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        proc_name = _lookup_pid_exe_name(k32, int(pid.value))
        if proc_name and proc_name.lower() in _IGNORED_SHELL_PROCS:
            return True
        if exclude_playfast and _is_playfast_proc_name(proc_name):
            return True
        results.append((hwnd, title, proc_name, minimized))
        return len(results) < limit

    u32.EnumWindows(_cb, 0)
    return results


class WindowsHostOSBackend(HostOSBackend):
    """Windows 10/11 `HostOSBackend` implementation."""

    device_target = "windows"

    def configure_binary_stdio(self) -> tuple[Any, Any]:
        if sys.platform == "win32":
            import msvcrt

            msvcrt.setmode(sys.stdin.fileno(), os.O_BINARY)
            msvcrt.setmode(sys.stdout.fileno(), os.O_BINARY)
        return super().configure_binary_stdio()

    def register_dll_directories(self, dirs: list[Path]) -> None:
        if sys.platform == "win32" and hasattr(os, "add_dll_directory"):
            for d in dirs:
                if d.is_dir():
                    try:
                        os.add_dll_directory(str(d))
                    except OSError:
                        pass

    def init_process_environment(self) -> None:
        if sys.platform != "win32":
            return
        from skydive_agent.actions.windows_executor import enable_windows_dpi_awareness

        enable_windows_dpi_awareness()

    def list_displays(self) -> list[dict[str, Any]]:
        from skydive_agent.actions.windows_executor import list_windows_displays

        return list(list_windows_displays())

    def resolve_display(self, display_target: str) -> dict[str, Any]:
        from skydive_agent.actions.windows_executor import resolve_windows_display

        return dict(resolve_windows_display(display_target))

    def capture_screen(self, *, max_edge: int, display_target: str) -> Any:
        from skydive_agent.actions.windows_executor import capture_windows_image

        return capture_windows_image(max_edge=max_edge, display_target=display_target)

    def crop_roi_image(
        self,
        raw_image: Any,
        roi_bounds: tuple[int, int, int, int],
        *,
        max_edge: int,
    ) -> tuple[Any, tuple[int, int, int, int]]:
        from PIL import Image
        from skydive_agent.actions.windows_executor import WindowsScreenImage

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
        return WindowsScreenImage(cropped, eff_bounds, raw_image.display_id), mon_bounds

    def create_executor(
        self,
        *,
        input_proxy: Any,
        display_target: str,
        click_hover_ms: int = 26,
        click_hold_ms: int = 39,
    ) -> Any:
        return create_playfast_windows_executor(
            input_proxy=input_proxy,
            display_target=display_target,
            click_hover_ms=click_hover_ms,
            click_hold_ms=click_hold_ms,
            protect_self=bool(self.protect_self),
        )

    def is_foreground_protected(self) -> bool:
        return bool(self.protect_self) and is_foreground_playfast_window()

    def install_executor_hooks(self, backend_getter: Any = None) -> None:
        global _EXECUTOR_HOOKS_INSTALLED, _ACTIVE_BACKEND_GETTER
        if backend_getter is not None:
            _ACTIVE_BACKEND_GETTER = backend_getter
        if sys.platform != "win32" or _EXECUTOR_HOOKS_INSTALLED:
            return
        import skydive_agent.actions.windows_executor as win_mod

        orig_open_app = win_mod.WindowsExecutor._open_app
        orig_open_url = win_mod.WindowsExecutor._open_url

        def _current_backend() -> HostOSBackend:
            if callable(_ACTIVE_BACKEND_GETTER):
                try:
                    resolved = _ACTIVE_BACKEND_GETTER()
                    if resolved is not None:
                        return resolved
                except Exception:
                    pass
            from . import get_host_os_backend

            return get_host_os_backend()

        async def _patched_open_app(self_ex: Any, raw_name: str) -> None:
            cur_backend = _current_backend()
            cleaned = raw_name.strip().strip('"').strip("'")
            if not cleaned:
                return
            if cur_backend.protect_self and _is_playfast_target_query(cleaned):
                raise PlayfastSelfProtectionError(
                    "Blocked: cannot launch or interact with Playfast (self-protection)."
                )
            if any(ch in cleaned for ch in "&|<>^;`\r\n\x00"):
                raise ValueError(f"Unsafe Windows application name: {raw_name!r}")
            mapped = win_mod.WINDOWS_APP_ALIASES.get(cleaned.lower(), win_mod.WINDOWS_APP_ALIASES.get(cleaned, cleaned))
            if cur_backend.protect_self and _is_playfast_target_query(mapped):
                raise PlayfastSelfProtectionError(
                    "Blocked: cannot launch or interact with Playfast (self-protection)."
                )
            if any(ch in mapped for ch in "&|<>^;`\r\n\x00"):
                raise ValueError(f"Unsafe Windows application target: {mapped!r}")
            verified = False
            if re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*:", mapped) and not re.match(r"^[a-zA-Z]:[\\/]", mapped):
                launch_target = mapped
                verified = True
            elif os.path.exists(mapped):
                launch_target = mapped
                verified = True
            else:
                target = shutil.which(mapped)
                if not target and not mapped.lower().endswith(".exe"):
                    target = shutil.which(mapped + ".exe")
                if not target:
                    target = win_mod._find_windows_shortcut(mapped) or win_mod._find_windows_shortcut(cleaned)
                if not target:
                    target = _resolve_windows_app_path(mapped) or _resolve_windows_app_path(cleaned)
                if target:
                    launch_target = target
                    verified = True
                else:
                    launch_target = mapped
            if not verified:
                await orig_open_app(self_ex, raw_name)
                return
            opened = await asyncio.to_thread(cur_backend.launch_detached, launch_target)
            if not opened:
                await orig_open_app(self_ex, raw_name)
                return
            if self_ex.app_open_wait_ms > 0:
                await asyncio.sleep(self_ex.app_open_wait_ms / 1000.0)

        async def _patched_open_url(self_ex: Any, raw_url: str) -> None:
            cur_backend = _current_backend()
            url = raw_url.strip()
            if not url:
                return
            if re.search(r"[\x00-\x1f\x7f\"'<>]", url):
                raise ValueError(f"Unsafe URL characters: {raw_url!r}")
            if cur_backend.protect_self and _is_playfast_target_query(url):
                raise PlayfastSelfProtectionError(
                    "Blocked: cannot open Playfast target via open_url (self-protection)."
                )
            if not re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*://", url):
                url = "https://" + url
            low_url = url.lower()
            if not (low_url.startswith("http://") or low_url.startswith("https://")):
                raise ValueError(f"Disallowed URL scheme in open_url: {raw_url!r}")
            opened = await asyncio.to_thread(cur_backend.launch_detached, url)
            if not opened:
                await orig_open_url(self_ex, raw_url)
                return
            if self_ex.app_open_wait_ms > 0:
                await asyncio.sleep(self_ex.app_open_wait_ms / 1000.0)

        win_mod.WindowsExecutor._open_app = _patched_open_app
        win_mod.WindowsExecutor._open_url = _patched_open_url
        _EXECUTOR_HOOKS_INSTALLED = True

    def is_elevation_error(self, err: str | None) -> bool:
        return bool(err and "Windows UIPI" in str(err))

    def rewrite_elevation_error(self, err: str) -> str:
        return rewrite_playfast_uipi_error(err)

    def launch_detached(self, target: str) -> bool:
        return shell_open_detached(target)

    def is_cursor_busy(self) -> TriStateBool:
        if sys.platform != "win32":
            return None
        try:
            u32, _, _, _, _ = _get_win32_probe_dlls()
            ci = _CURSORINFO()
            ci.cbSize = ctypes.sizeof(_CURSORINFO)
            if not u32.GetCursorInfo(ctypes.byref(ci)):
                return None
            if not (ci.flags & 0x00000001):  # CURSOR_SHOWING
                return False
            wait_cur = u32.LoadCursorW(None, ctypes.cast(32514, wt.LPCWSTR))  # IDC_WAIT
            app_starting = u32.LoadCursorW(None, ctypes.cast(32650, wt.LPCWSTR))  # IDC_APPSTARTING
            return bool(ci.hCursor and ci.hCursor in (wait_cur, app_starting))
        except Exception:
            return None

    def query_desktop_state(self) -> DesktopStateSnapshot:
        if sys.platform != "win32":
            return DesktopStateSnapshot()
        try:
            u32, k32, a32, imm32, dwm = _get_win32_probe_dlls()
            hwnd_raw = u32.GetForegroundWindow()
            hwnd = int(hwnd_raw or 0)
            fg_is_playfast = bool(self.protect_self and _is_playfast_hwnd(u32, k32, hwnd))
            bg_entries = _enumerate_user_windows(
                u32, k32, dwm, exclude_hwnd=hwnd, limit=6, exclude_playfast=bool(self.protect_self)
            )
            open_win_labels: list[str] = []
            for _, b_title, b_proc, b_min in bg_entries:
                short_t = b_title if len(b_title) <= 44 else (b_title[:41] + "...")
                tag = f'"{short_t}"'
                if b_proc:
                    tag += f" ({b_proc})"
                if b_min:
                    tag += " [minimized]"
                open_win_labels.append(tag)

            if not hwnd or fg_is_playfast:
                return DesktopStateSnapshot(
                    cursor_busy=self.is_cursor_busy(),
                    open_windows=tuple(open_win_labels),
                )

            buf = ctypes.create_unicode_buffer(512)
            u32.GetWindowTextW(hwnd, buf, 512)
            title = buf.value.strip() or None

            rc = wt.RECT()
            wrect: tuple[int, int, int, int] | None = None
            if u32.GetWindowRect(hwnd, ctypes.byref(rc)):
                wrect = (int(rc.left), int(rc.top), max(0, int(rc.right - rc.left)), max(0, int(rc.bottom - rc.top)))

            pid = wt.DWORD(0)
            tid = int(u32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid)) or 0)
            proc_name: str | None = _lookup_pid_exe_name(k32, int(pid.value))
            elevated: TriStateBool = None
            if pid.value:
                hproc = k32.OpenProcess(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
                if hproc:
                    try:
                        tok = wt.HANDLE()
                        if a32.OpenProcessToken(hproc, 0x0008, ctypes.byref(tok)) and tok:
                            try:
                                elev_val = wt.DWORD(0)
                                rlen = wt.DWORD(0)
                                if a32.GetTokenInformation(
                                    tok, 20, ctypes.byref(elev_val), ctypes.sizeof(elev_val), ctypes.byref(rlen)
                                ):
                                    elevated = bool(elev_val.value)
                            finally:
                                k32.CloseHandle(tok)
                    finally:
                        k32.CloseHandle(hproc)

            focus_id: int | None = None
            has_caret: TriStateBool = None
            if u32.IsIconic(hwnd):
                has_caret = False
            elif tid:
                gti = _GUITHREADINFO()
                gti.cbSize = ctypes.sizeof(_GUITHREADINFO)
                if u32.GetGUIThreadInfo(tid, ctypes.byref(gti)):
                    f_hwnd = int(gti.hwndFocus or 0)
                    focus_id = f_hwnd or None
                    if gti.hwndCaret or (gti.flags & 0x0001):
                        has_caret = True
                    elif f_hwnd == 0:
                        has_caret = False
                    else:
                        cbuf = ctypes.create_unicode_buffer(128)
                        if u32.GetClassNameW(f_hwnd, cbuf, 128):
                            cls_low = cbuf.value.strip().lower()
                            if any(k in cls_low for k in _CLASSIC_EDIT_CLASSES):
                                has_caret = True
                            else:
                                # Custom-rendered UI (Chromium/Electron/Qt/DirectX): keep tri-state None
                                # so we never falsely report "unfocused" when a web/game input is active.
                                has_caret = None

            ime_mode: TriStateIME = "unknown"
            try:
                hkl = int(u32.GetKeyboardLayout(tid) or 0)
                primary_lang = hkl & 0x03FF
                if primary_lang == 0x09:  # LANG_ENGLISH
                    ime_mode = "en"
                elif primary_lang in (0x04, 0x11, 0x12):  # Chinese / Japanese / Korean
                    target_for_ime = focus_id or hwnd
                    ime_wnd = imm32.ImmGetDefaultIMEWnd(target_for_ime)
                    if ime_wnd:
                        open_res = ctypes.c_size_t(0)
                        # WM_IME_CONTROL (0x0283), IMC_GETOPENSTATUS (0x0005), SMTO_ABORTIFHUNG (0x0002), 20ms cap
                        if u32.SendMessageTimeoutW(
                            ime_wnd, 0x0283, 0x0005, 0, 0x0002, 20, ctypes.byref(open_res)
                        ):
                            if not open_res.value:
                                ime_mode = "en"
                            else:
                                conv_res = ctypes.c_size_t(0)
                                # IMC_GETCONVERSIONMODE (0x0001): bit 0 (IME_CMODE_NATIVE) == 1 means CJK active
                                if u32.SendMessageTimeoutW(
                                    ime_wnd, 0x0283, 0x0001, 0, 0x0002, 20, ctypes.byref(conv_res)
                                ):
                                    ime_mode = "cjk" if (conv_res.value & 0x0001) else "en"
                                else:
                                    ime_mode = "cjk"
            except Exception:
                ime_mode = "unknown"

            return DesktopStateSnapshot(
                window_title=title,
                process_name=proc_name,
                window_rect=wrect,
                is_elevated=elevated,
                focus_id=focus_id,
                has_text_caret=has_caret,
                ime_mode=ime_mode,
                cursor_busy=self.is_cursor_busy(),
                open_windows=tuple(open_win_labels),
            )
        except Exception:
            return DesktopStateSnapshot()

    def focus_window_status(self, query: str) -> tuple[TriStateBool, str | None]:
        if sys.platform != "win32":
            return None, "focus_window_unsupported_on_host_os"
        needle = (query or "").strip().lower()
        if not needle:
            return False, "empty_window_query"
        if self.protect_self and _is_playfast_target_query(needle):
            return False, "playfast_self_protected"
        needle_stem = needle[:-4] if needle.endswith(".exe") else needle
        try:
            u32, k32, _, _, dwm = _get_win32_probe_dlls()
            candidates = _enumerate_user_windows(
                u32, k32, dwm, exclude_hwnd=0, limit=32, exclude_playfast=bool(self.protect_self)
            )
            scored: list[tuple[int, int]] = []
            for hwnd, title, proc_name, _ in candidates:
                t_low = title.lower()
                p_low = (proc_name or "").lower()
                p_stem = p_low[:-4] if p_low.endswith(".exe") else p_low
                if p_low == needle or (needle_stem and p_stem == needle_stem) or t_low == needle:
                    scored.append((0, hwnd))
                elif t_low.startswith(needle) or (needle_stem and p_stem.startswith(needle_stem)):
                    scored.append((1, hwnd))
                elif needle in t_low or (needle_stem and needle_stem in p_stem):
                    scored.append((2, hwnd))
            if not scored:
                return False, f"window_not_found:{query}"
            scored.sort(key=lambda item: item[0])
            target = scored[0][1]

            if int(u32.GetForegroundWindow() or 0) == target and not u32.IsIconic(target):
                return True, None
            if u32.IsIconic(target):
                u32.ShowWindow(target, 9)  # SW_RESTORE

            fg_now = int(u32.GetForegroundWindow() or 0)
            cur_tid = int(k32.GetCurrentThreadId() or 0)
            fg_pid = wt.DWORD(0)
            fg_tid = int(u32.GetWindowThreadProcessId(fg_now, ctypes.byref(fg_pid)) or 0) if fg_now else 0
            attached = False
            if cur_tid and fg_tid and cur_tid != fg_tid:
                attached = bool(u32.AttachThreadInput(cur_tid, fg_tid, True))
            try:
                u32.BringWindowToTop(target)
                ok = bool(u32.SetForegroundWindow(target))
            finally:
                if attached:
                    u32.AttachThreadInput(cur_tid, fg_tid, False)
            if ok or int(u32.GetForegroundWindow() or 0) == target:
                return True, None
            return (
                False,
                f"window_focus_failed:{query} (matched window could not be brought to foreground; it may be elevated/Admin)",
            )
        except Exception:
            return None, "focus_window_unsupported_on_host_os"

    def focus_window(self, query: str) -> TriStateBool:
        matched, _ = self.focus_window_status(query)
        return matched

    def paste_text_via_clipboard(self, text: str) -> TriStateBool:
        if sys.platform != "win32":
            return None
        try:
            u32, k32, _, _, _ = _get_win32_probe_dlls()
            opened = False
            for attempt in range(3):
                if u32.OpenClipboard(None):
                    opened = True
                    break
                if attempt < 2:
                    time.sleep(0.008)
            if not opened:
                return False
            try:
                u32.EmptyClipboard()
                raw = (text or "").encode("utf-16-le") + b"\x00\x00"
                hmem = k32.GlobalAlloc(0x0042, len(raw))  # GHND
                if not hmem:
                    return False
                owned = True
                try:
                    ptr = k32.GlobalLock(hmem)
                    if not ptr:
                        return False
                    try:
                        ctypes.memmove(ptr, raw, len(raw))
                    finally:
                        k32.GlobalUnlock(hmem)
                    if not u32.SetClipboardData(13, hmem):  # CF_UNICODETEXT
                        return False
                    owned = False
                finally:
                    if owned:
                        k32.GlobalFree(hmem)
            finally:
                u32.CloseClipboard()
            return True
        except Exception:
            return None

    def path_exists_on_host(self, raw_path: str) -> TriStateBool:
        """Probe only local fixed-drive paths on Windows so UNC / mapped network drives never block."""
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
            if sys.platform == "win32":
                drive = p.drive
                if not drive or len(drive) < 2 or drive[1] != ":":
                    return None
                _, k32, _, _, _ = _get_win32_probe_dlls()
                if int(k32.GetDriveTypeW(f"{drive}\\")) != _DRIVE_FIXED:
                    return None
            return p.exists()
        except Exception:
            return None

    def get_playfast_data_dir(self) -> Path:
        local_app = os.environ.get("LOCALAPPDATA", "").strip()
        base = Path(local_app) if local_app else (Path.home() / "AppData" / "Local")
        return base / "Playfast"
