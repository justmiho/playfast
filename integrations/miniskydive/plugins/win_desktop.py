"""Plugin: Windows desktop & Apex Pro-Gamer mouse kinematics enhancements.

Provides four non-invasive Windows host adaptations on top of upstream `WindowsExecutor`:
  1. Out-of-process `open_app` / `open_url` delegation to `explorer.exe` (`IShellWindows`
     LocalServer32 COM + WMI `Win32_Process.Create` fallback) so launched apps/games escape
     any parent Win32 Job Object and never die when remote control disconnects.
  2. Apex Pro-Gamer Mouse Kinematics (mouse-only; keyboard `type`/`press`/`hotkey` untouched):
     - Exact start (`GetCursorPos`) and exact target landing (zero start/end point drift).
     - Fast ballistic wrist-arc Cubic Bézier flick (`~35-60ms` short hop, `~70-135ms` cross-screen)
       with late deceleration brake sampled via thread-local `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`
       (zero global `timeBeginPeriod` OS interrupt overhead, 0% idle CPU).
     - Cross-frame hover settle + press hold on `click` / `right_click` / `double_click`.
     - 5-stage `drag` (glide & hover -> stationary grab hold `42-68ms` -> threshold-breaking curved
       drag -> stationary drop hold `45-72ms` -> release) + DSML `drag(x,y,x2,y2)` alias recovery.
     - Explicit `long_press X Y [MS]` command and multi-notch natural `scroll` wheel pulses.
  3. `PlayfastService` (`SYSTEM`) `SendInput` pipe proxy integration for elevated UIPI windows.
  4. Gated global `Esc` monitor (`remote_esc_stop`, default `False` so in-game `Esc` presses
     do not accidentally abort AI sessions).
"""
from __future__ import annotations

import asyncio
import ctypes
import ctypes.wintypes as wt
import math
import os
import random
import re
import shutil
import subprocess
import sys
import threading
import time
from typing import Any

from . import BridgePlugin, PluginManager

_TIMER_TLS = threading.local()
_CREATE_WAITABLE_TIMER_HIGH_RESOLUTION = 0x00000002
_TIMER_ALL_ACCESS = 0x001F0003


def _get_thread_hr_timer() -> int:
    if sys.platform != "win32":
        return 0
    h = getattr(_TIMER_TLS, "handle", None)
    if h is not None:
        return h
    try:
        k32 = ctypes.windll.kernel32
        k32.CreateWaitableTimerExW.argtypes = [wt.LPVOID, wt.LPCWSTR, wt.DWORD, wt.DWORD]
        k32.CreateWaitableTimerExW.restype = wt.HANDLE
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
    _TIMER_TLS.handle = handle
    return handle


def _hr_sleep_ms(ms: float) -> None:
    """Sleep `ms` milliseconds using a thread-local high-resolution waitable timer (no global clock change)."""
    if ms <= 0.15:
        return
    if sys.platform == "win32":
        h = _get_thread_hr_timer()
        if h:
            due = ctypes.c_int64(-max(1, int(round(ms * 10000.0))))
            k32 = ctypes.windll.kernel32
            if k32.SetWaitableTimer(wt.HANDLE(h), ctypes.byref(due), 0, None, None, False):
                k32.WaitForSingleObject(wt.HANDLE(h), max(15, int(ms) + 30))
                return
    time.sleep(ms / 1000.0)


def _jitter_ms(mean_ms: float, std_ms: float, low_ms: float, high_ms: float) -> float:
    return max(low_ms, min(high_ms, random.gauss(mean_ms, std_ms)))


def _read_os_cursor_pos() -> tuple[int, int] | None:
    if sys.platform != "win32":
        return None
    pt = wt.POINT()
    try:
        if ctypes.windll.user32.GetCursorPos(ctypes.byref(pt)):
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


def shell_open_detached(target: str) -> bool:
    """Launch an app or URL via out-of-process Desktop Shell (`explorer.exe`) / WMI."""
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
        "  $escaped = $t.Replace('\"', '\"\"'); "
        "  $r = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{ CommandLine = ('cmd.exe /c start \"\" \"' + $escaped + '\"') }; "
        "  if ($null -eq $r -or $r.ReturnValue -ne 0) { exit 1 } "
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


def create_playfast_windows_executor(
    *,
    input_proxy: Any,
    display_target: str,
    click_hover_ms: int = 26,
    click_hold_ms: int = 39,
) -> Any:
    """Create a `WindowsExecutor` subclass with Apex Pro-Gamer mouse kinematics & SYSTEM input proxy."""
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

    if input_proxy is not None:
        win_exec_mod.check_windows_uipi_target = lambda px=None, py=None: (True, "")

    move_abs_flags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK

    class _PlayfastWindowsExecutor(WindowsExecutor):
        def __init__(self, *ex_args: Any, hover_ms: int = 26, hold_ms: int = 39, **ex_kwargs: Any) -> None:
            super().__init__(*ex_args, **ex_kwargs)
            self.click_hover_ms = max(0, int(hover_ms))
            self.click_hold_ms = max(0, int(hold_ms))
            self._last_cursor_xy: tuple[int, int] | None = None

        def _dispatch_raw(self, batch: list[Any]) -> None:
            if not batch or sys.platform != "win32":
                return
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

        def _current_cursor_start(self, fallback_x: int, fallback_y: int) -> tuple[int, int]:
            os_pos = _read_os_cursor_pos()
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

            # In-place repeat clicks (< 1.5 px): zero wasted trajectory time, exact pixel lock.
            if dist < 1.5:
                if (sx, sy) != (tx, ty):
                    self._emit_abs_move(tx, ty, vbounds)
                return

            # Tiny micro-adjustment (< 10 px): 2-step crisp snap ending at exact (tx, ty).
            if dist < 10.0:
                mx = int(round(sx + vx * 0.55))
                my = int(round(sy + vy * 0.55))
                if (mx, my) != (sx, sy) and (mx, my) != (tx, ty):
                    self._emit_abs_move(mx, my, vbounds)
                    _hr_sleep_ms(_jitter_ms(7.0, 1.5, 5.0, 10.0))
                self._emit_abs_move(tx, ty, vbounds)
                return

            # Apex Pro-Gamer duration curve: fast ballistic flick vs controlled drag pull.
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

            step_slice_ms = 5.5  # ~180 Hz sampling: exceeds 60/144fps polling with <1ms total CPU
            dur_s = dur_ms / 1000.0
            t0 = time.perf_counter()
            last_sent = (sx, sy)

            while True:
                elapsed = time.perf_counter() - t0
                u = elapsed / dur_s if dur_s > 0.0 else 1.0
                if u >= 1.0:
                    break

                if break_drag_threshold:
                    # Gentle initial pull across OS/game drag threshold, brisk mid-flight, smooth late brake.
                    smooth = u * u * (3.0 - 2.0 * u)
                    out_pow = 1.0 - ((1.0 - u) ** 2.15)
                    s = 0.58 * smooth + 0.42 * out_pow
                else:
                    # Explosive pro-gamer flick launch + crisp late deceleration brake.
                    s = 1.0 - ((1.0 - u) ** 2.6)

                bx, by = _cubic_bezier_point(p0, p1, p2, p3, s)
                # Windowed micro-tremor vanishes strictly to 0 at s=0 and s=1 -> zero endpoint drift.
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

            # Guarantee exact final landing coordinate with 0 px drift.
            if last_sent != (tx, ty):
                self._emit_abs_move(tx, ty, vbounds)

        def _exec_win32_sync(self, cmd: Any, frame: Any) -> None:
            verb = cmd.verb.lower()
            # Keyboard & canvas-stroke actions remain 100% untouched upstream behavior.
            if verb in ("type", "press", "hotkey", "stroke", "circle", "ellipse"):
                super()._exec_win32_sync(cmd, frame)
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

            def _guard_uipi(tx: int | None = None, ty: int | None = None) -> None:
                allowed, reason = win_exec_mod.check_windows_uipi_target(tx, ty)
                if not allowed:
                    raise WindowsUIPIError(reason)

            if verb == "move":
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                self._glide_cursor_to(px, py, vbounds)
                return

            if verb in ("click", "right_click", "double_click"):
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                _guard_uipi(px, py)
                self._glide_cursor_to(px, py, vbounds)
                _hr_sleep_ms(_jitter_ms(26.0, 3.8, 19.0, 35.0))
                btn = "right" if verb == "right_click" else str(cmd.args.get("button", "left")).lower()
                if btn == "right":
                    down_f, up_f = MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP
                elif btn == "middle":
                    down_f, up_f = MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP
                else:
                    down_f, up_f = MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP

                self._dispatch_raw([self._mouse_input(down_f)])
                try:
                    _hr_sleep_ms(_jitter_ms(39.0, 5.0, 30.0, 52.0))
                finally:
                    self._dispatch_raw([self._mouse_input(up_f)])

                if verb == "double_click":
                    _hr_sleep_ms(_jitter_ms(55.0, 6.0, 44.0, 72.0))
                    self._dispatch_raw([self._mouse_input(down_f)])
                    try:
                        _hr_sleep_ms(_jitter_ms(35.0, 4.5, 28.0, 48.0))
                    finally:
                        self._dispatch_raw([self._mouse_input(up_f)])
                return

            if verb == "long_press":
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                hold_ms = max(80.0, min(10000.0, float(cmd.args.get("ms", 550))))
                _guard_uipi(px, py)
                self._glide_cursor_to(px, py, vbounds)
                _hr_sleep_ms(_jitter_ms(26.0, 3.8, 19.0, 35.0))
                self._dispatch_raw([self._mouse_input(MOUSEEVENTF_LEFTDOWN)])
                try:
                    _hr_sleep_ms(hold_ms * random.uniform(0.96, 1.04))
                finally:
                    self._dispatch_raw([self._mouse_input(MOUSEEVENTF_LEFTUP)])
                return

            if verb == "mouse_down":
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                _guard_uipi(px, py)
                self._glide_cursor_to(px, py, vbounds)
                _hr_sleep_ms(_jitter_ms(24.0, 3.5, 18.0, 32.0))
                self._dispatch_raw([self._mouse_input(MOUSEEVENTF_LEFTDOWN)])
                return

            if verb == "mouse_up":
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                _guard_uipi(px, py)
                self._glide_cursor_to(px, py, vbounds, break_drag_threshold=True)
                _hr_sleep_ms(_jitter_ms(34.0, 4.5, 25.0, 46.0))
                self._dispatch_raw([self._mouse_input(MOUSEEVENTF_LEFTUP)])
                return

            if verb == "drag":
                x1, y1 = _pt(cmd.args["x1"], cmd.args["y1"])
                x2, y2 = _pt(cmd.args["x2"], cmd.args["y2"])
                _guard_uipi(x1, y1)
                # Stage 1: Glide into exact grab point & hover settle
                self._glide_cursor_to(x1, y1, vbounds)
                _hr_sleep_ms(_jitter_ms(26.0, 3.8, 20.0, 35.0))
                # Stage 2: Press & stationary grab hold (never 0ms move after press!)
                self._dispatch_raw([self._mouse_input(MOUSEEVENTF_LEFTDOWN)])
                try:
                    _hr_sleep_ms(_jitter_ms(52.0, 6.0, 42.0, 68.0))
                    # Stage 3: Threshold-breaking curved drag to exact drop point
                    self._glide_cursor_to(
                        x2,
                        y2,
                        vbounds,
                        break_drag_threshold=True,
                        start_override=(x1, y1),
                    )
                    # Stage 4: Stationary drop hold so drop target / shop sell zone registers
                    _hr_sleep_ms(_jitter_ms(55.0, 6.5, 45.0, 72.0))
                finally:
                    # Stage 5: Guaranteed button release
                    self._dispatch_raw([self._mouse_input(MOUSEEVENTF_LEFTUP)])
                _hr_sleep_ms(_jitter_ms(19.0, 2.5, 15.0, 25.0))
                return

            if verb == "scroll":
                px, py = _pt(cmd.args["x"], cmd.args["y"])
                _guard_uipi(px, py)
                self._glide_cursor_to(px, py, vbounds)
                _hr_sleep_ms(_jitter_ms(19.0, 2.5, 14.0, 25.0))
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


class WinDesktopPlugin(BridgePlugin):
    name = "win_desktop"
    wire_verbs = frozenset({"long_press"})

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.actions as actions_pkg
        import skydive_agent.actions.parser as parser_mod
        import skydive_agent.agent.prompts as prompts_mod
        import skydive_agent.agent.runtime as runtime_mod
        import skydive_agent.api.skydive_session as session_mod
        from skydive_agent.types import ActionCommand

        # 1. Inject `long_press X Y [MS]` into the shared immutable System Prompt.
        cmd_anchor = "     right_click X Y\n"
        cmd_addition = "     long_press X Y [MS] (press and hold left mouse button at X Y for MS milliseconds, default 550ms)\n"
        if "long_press X Y" not in prompts_mod._SYSTEM_PROMPT_TEMPLATE and cmd_anchor in prompts_mod._SYSTEM_PROMPT_TEMPLATE:
            prompts_mod._SYSTEM_PROMPT_TEMPLATE = prompts_mod._SYSTEM_PROMPT_TEMPLATE.replace(
                cmd_anchor, cmd_anchor + cmd_addition, 1
            )
            prompts_mod.SHARED_SYSTEM_PROMPT = prompts_mod.build_system_prompt("macos")

        # 2. Extend action parser & DSML translator with `long_press` and `drag(x, y, x2, y2)` parameter aliases.
        orig_parse_action_line = parser_mod.parse_action_line
        orig_dsml_to_line = parser_mod._dsml_block_to_line

        def _patched_parse_action_line(raw_line: str) -> ActionCommand | None:
            cmd = orig_parse_action_line(raw_line)
            if cmd is not None:
                return cmd
            line = parser_mod._clean_line(raw_line)
            if not line or line.startswith("#") or line.startswith("```"):
                return None
            parts = line.split(None, 1)
            if not parts:
                return None
            verb = parts[0].lower()
            body = parts[1].strip() if len(parts) == 2 else ""
            if verb in ("long_press", "long_click"):
                toks = [
                    tok.strip("()[]")
                    for tok in re.split(r"[\s,;，]+", body)
                    if tok.strip("()[]")
                ]
                if len(toks) >= 2:
                    try:
                        x, y = parser_mod._parse_xy(toks[0], toks[1])
                        ms = parser_mod._parse_wait_ms(toks[2]) if len(toks) >= 3 else 550
                        ms = max(80, min(10000, ms))
                        return ActionCommand(verb="long_press", args={"x": x, "y": y, "ms": ms}, raw=line)
                    except (ValueError, TypeError, OverflowError):
                        return None
            return None

        dsml_param_re = re.compile(
            r'<[｜|]DSML[｜|]\s*parameter\s+name=["\']([A-Za-z0-9_]+)["\'][^>]*>(.*?)</[｜|]DSML[｜|]\s*parameter\s*>',
            re.DOTALL,
        )

        def _patched_dsml_to_line(verb: str, inner: str) -> str | None:
            res = orig_dsml_to_line(verb, inner)
            if res is not None:
                return res
            params = {k.strip().lower(): v.strip() for k, v in dsml_param_re.findall(inner)}
            v = verb.strip().lower()
            if v == "drag":
                x1 = params.get("x1", params.get("x", params.get("start_x")))
                y1 = params.get("y1", params.get("y", params.get("start_y")))
                x2 = params.get("x2", params.get("end_x"))
                y2 = params.get("y2", params.get("end_y"))
                if x1 is not None and y1 is not None and x2 is not None and y2 is not None:
                    return f"drag {x1} {y1} {x2} {y2}"
            if v in ("long_press", "long_click"):
                x_val = params.get("x", params.get("cx"))
                y_val = params.get("y", params.get("cy"))
                if x_val is not None and y_val is not None:
                    ms_val = params.get("ms", params.get("duration", "550"))
                    return f"long_press {x_val} {y_val} {ms_val}"
            return None

        parser_mod.parse_action_line = _patched_parse_action_line
        parser_mod._dsml_block_to_line = _patched_dsml_to_line
        actions_pkg.parse_action_line = _patched_parse_action_line
        runtime_mod.parse_action_line = _patched_parse_action_line
        try:
            import skydive_agent.llm.realtime_bridge as realtime_mod
            realtime_mod.parse_action_line = _patched_parse_action_line
        except Exception:
            pass

        orig_translate = session_mod.translate_command_to_skydive

        def _patched_translate(
            cmd: ActionCommand,
            frame: Any,
            *,
            display_id: int = 0,
            coord_space: str = "normalized",
            model_frame: Any = None,
        ) -> tuple[str | None, dict[str, Any] | None]:
            if cmd.verb.lower() == "long_press":
                w, h = session_mod._frame_size(frame)
                src_w = model_frame.width if model_frame and getattr(model_frame, "width", 0) > 0 else w
                src_h = model_frame.height if model_frame and getattr(model_frame, "height", 0) > 0 else h
                nx, ny = cmd.args["x"], cmd.args["y"]
                if coord_space == "pixel":
                    sx = float(nx) * (w / float(src_w)) if src_w != w else float(nx)
                    sy = float(ny) * (h / float(src_h)) if src_h != h else float(ny)
                    px = max(0, min(w - 1, int(round(sx))))
                    py = max(0, min(h - 1, int(round(sy))))
                else:
                    px = session_mod._pixel(float(nx), w, coord_space)
                    py = session_mod._pixel(float(ny), h, coord_space)
                ms = max(80, min(10000, int(cmd.args.get("ms", 550))))
                return f"long_press {px} {py} {ms}", {"x": px, "y": py, "display": display_id}
            return orig_translate(
                cmd,
                frame,
                display_id=display_id,
                coord_space=coord_space,
                model_frame=model_frame,
            )

        session_mod.translate_command_to_skydive = _patched_translate

        if sys.platform != "win32":
            return
        import skydive_agent.actions.windows_executor as win_mod

        orig_open_app = win_mod.WindowsExecutor._open_app
        orig_open_url = win_mod.WindowsExecutor._open_url

        async def _patched_open_app(self_ex: Any, raw_name: str) -> None:
            cleaned = raw_name.strip().strip('"').strip("'")
            if not cleaned:
                return
            if any(ch in cleaned for ch in "&|<>^;`\r\n\x00"):
                raise ValueError(f"Unsafe Windows application name: {raw_name!r}")
            mapped = win_mod.WINDOWS_APP_ALIASES.get(cleaned.lower(), win_mod.WINDOWS_APP_ALIASES.get(cleaned, cleaned))
            if any(ch in mapped for ch in "&|<>^;`\r\n\x00"):
                raise ValueError(f"Unsafe Windows application target: {mapped!r}")
            if re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*:", mapped) and not re.match(r"^[a-zA-Z]:[\\/]", mapped):
                launch_target = mapped
            else:
                target = shutil.which(mapped)
                if not target and not mapped.lower().endswith(".exe"):
                    target = shutil.which(mapped + ".exe")
                if not target:
                    target = win_mod._find_windows_shortcut(mapped) or win_mod._find_windows_shortcut(cleaned)
                launch_target = target or mapped
            opened = await asyncio.to_thread(shell_open_detached, launch_target)
            if not opened:
                await orig_open_app(self_ex, raw_name)
                return
            if self_ex.app_open_wait_ms > 0:
                await asyncio.sleep(self_ex.app_open_wait_ms / 1000.0)

        async def _patched_open_url(self_ex: Any, raw_url: str) -> None:
            url = raw_url.strip()
            if not url:
                return
            if not re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*://", url):
                url = "https://" + url
            opened = await asyncio.to_thread(shell_open_detached, url)
            if not opened:
                await orig_open_url(self_ex, raw_url)
                return
            if self_ex.app_open_wait_ms > 0:
                await asyncio.sleep(self_ex.app_open_wait_ms / 1000.0)

        win_mod.WindowsExecutor._open_app = _patched_open_app
        win_mod.WindowsExecutor._open_url = _patched_open_url

    def on_bridge_init(self, bridge: Any) -> None:
        if not hasattr(bridge, "click_hover_ms"):
            bridge.click_hover_ms = 26
        if not hasattr(bridge, "click_hold_ms"):
            bridge.click_hold_ms = 39
        if not hasattr(bridge, "remote_esc_stop"):
            bridge.remote_esc_stop = False

    def on_bridge_session_ready(self, bridge: Any, session: Any) -> None:
        orig_on_esc = getattr(session, "_on_global_esc", None)
        if callable(orig_on_esc):
            def _gated_on_esc(is_double: bool) -> None:
                if not getattr(bridge, "remote_esc_stop", False):
                    return
                goal_plugin = bridge.plugins.get("goal_supervisor")
                if goal_plugin is not None and hasattr(goal_plugin, "pause_if_running"):
                    goal_plugin.pause_if_running(bridge)
                orig_on_esc(is_double)

            session._on_global_esc = _gated_on_esc

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        if isinstance(pf_cfg.get("click_hover_ms"), int):
            bridge.click_hover_ms = max(0, min(300, int(pf_cfg["click_hover_ms"])))
            if bridge.executor is not None and hasattr(bridge.executor, "click_hover_ms"):
                bridge.executor.click_hover_ms = bridge.click_hover_ms
        if isinstance(pf_cfg.get("click_hold_ms"), int):
            bridge.click_hold_ms = max(0, min(300, int(pf_cfg["click_hold_ms"])))
            if bridge.executor is not None and hasattr(bridge.executor, "click_hold_ms"):
                bridge.executor.click_hold_ms = bridge.click_hold_ms
        if isinstance(pf_cfg.get("remote_esc_stop"), bool):
            bridge.remote_esc_stop = bool(pf_cfg["remote_esc_stop"])

    def export_config(self, bridge: Any) -> dict[str, Any]:
        return {
            "click_hover_ms": int(getattr(bridge, "click_hover_ms", 26)),
            "click_hold_ms": int(getattr(bridge, "click_hold_ms", 39)),
            "remote_esc_stop": bool(getattr(bridge, "remote_esc_stop", False)),
        }
