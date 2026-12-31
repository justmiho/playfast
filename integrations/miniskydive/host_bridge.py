"""Playfast thin host bridge for unmodified upstream MiniSkydive.

Runs the full unmodified upstream `skydive_agent` (`create_app`, `SkydiveAppSession`,
`SkyDiveRuntime`, `WindowsExecutor`, local/remote ASR, VAD, Realtime/Gemini Live,
Computer Memory, bash tool, etc.) on the controlled Windows host over Playfast's
anonymous stdin/stdout binary pipe:

  - Zero network ports opened on the host.
  - API key and URL arrive only over Playfast's encrypted QUIC tunnel via in-memory
    `POST /v1/config` RPC, never in argv and never persisted to disk on the host.
  - Screen capture (`_LiveScreenCapture`, `capture_windows_screen`) and GUI action
    execution (`WindowsExecutor`) run directly on the controlled host.
  - Upstream `/v1/session` JSON events and `/v1/*` RPC responses are forwarded verbatim
    to Playfast's controller UI.
  - On stdin EOF (remote disconnect), in-memory credentials are cleared immediately.
"""
from __future__ import annotations

import argparse
import asyncio
from collections import deque
from dataclasses import replace
import json
import os
from pathlib import Path
import re
import struct
import sys
import threading
import time
from typing import Any

# Pipe frame kinds (matching agent/agent_tunnel.h)
MSG_WS_JSON = 1
MSG_WS_AUDIO = 2
MSG_RPC_REQUEST = 3
MSG_RPC_RESPONSE = 4
MSG_HOST_STATUS = 5
MSG_HOST_DISPLAY_SYNC = 6
MSG_HOST_INPUT_INJECT = 7
MSG_HOST_INPUT_RESULT = 8

PIPE_HEADER = struct.Struct("!BI")
MEDIA_HEADER = struct.Struct(">BdI")
HOST_INPUT_HEADER = struct.Struct("!IH")
HOST_INPUT_ITEM = struct.Struct("!BxxxIiiI")
HOST_INPUT_RESULT = struct.Struct("!III")
HOST_INPUT_MAX_BATCH = 64
MAX_PAYLOAD = 262144

_WIRE_ACTIONS = {
    "move", "click", "double_click", "right_click", "drag", "scroll", "mouse_down", "mouse_up",
    "type", "press", "hotkey", "wait", "done", "noop", "zoom", "zoom_out",
}

_ROI_HOOKS_INSTALLED = False
_ROI_BOUNDS_TO_MONITOR: dict[tuple[int, int, int, int], tuple[int, int, int, int]] = {}
_CMD_ACTION_FRAMES: dict[int, Any] = {}


def _setup_stdio() -> tuple[Any, Any]:
    if sys.platform == "win32":
        import msvcrt
        msvcrt.setmode(sys.stdin.fileno(), os.O_BINARY)
        msvcrt.setmode(sys.stdout.fileno(), os.O_BINARY)
    raw_in = sys.stdin.buffer
    raw_out = sys.stdout.buffer
    # Redirect Python stdout prints to stderr so upstream logs never corrupt binary pipe framing.
    sys.stdout = sys.stderr
    return raw_in, raw_out


def _read_exact(stream: Any, size: int) -> bytes:
    chunks = bytearray()
    while len(chunks) < size:
        part = stream.read(size - len(chunks))
        if not part:
            raise EOFError
        chunks.extend(part)
    return bytes(chunks)


class PipeWriter:
    def __init__(self, stream: Any) -> None:
        self._stream = stream
        self._lock = threading.Lock()

    def send(self, kind: int, payload: bytes) -> None:
        if len(payload) > MAX_PAYLOAD:
            return
        frame = PIPE_HEADER.pack(kind, len(payload)) + payload
        with self._lock:
            self._stream.write(frame)
            self._stream.flush()

    def send_json(self, kind: int, obj: Any) -> None:
        data = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        self.send(kind, data)


class HostInputProxy:
    """Routes Win32 SendInput batches to Playfast's SYSTEM host worker over the private stdin/stdout pipe.

    Keeps the Python bridge and any child tools running under the standard interactive user token
    while allowing GUI clicks/typing into elevated windows (WeGame, Task Manager, installers, UAC).
    """

    def __init__(self, writer: PipeWriter) -> None:
        self._writer = writer
        self._lock = threading.Lock()
        self._next_id = 1
        self._pending: dict[int, tuple[threading.Event, list[tuple[int, int]]]] = {}
        self._closed = False

    def close(self) -> None:
        with self._lock:
            self._closed = True
            pending = list(self._pending.values())
        for ev, _ in pending:
            ev.set()

    def on_result(self, payload: bytes) -> None:
        if len(payload) != HOST_INPUT_RESULT.size:
            return
        req_id, sent, win32_err = HOST_INPUT_RESULT.unpack(payload)
        with self._lock:
            entry = self._pending.get(req_id)
        if entry is not None:
            ev, slot = entry
            slot.append((sent, win32_err))
            ev.set()

    def send_inputs(self, items: list[Any], *, timeout: float = 5.0) -> None:
        if not items:
            return
        for offset in range(0, len(items), HOST_INPUT_MAX_BATCH):
            self._send_chunk(items[offset : offset + HOST_INPUT_MAX_BATCH], timeout=timeout)

    def _send_chunk(self, chunk: list[Any], *, timeout: float) -> None:
        ev = threading.Event()
        slot: list[tuple[int, int]] = []
        with self._lock:
            if self._closed:
                raise RuntimeError("Playfast host input proxy closed")
            req_id = self._next_id
            self._next_id = (self._next_id % 0xFFFFFFFF) + 1
            self._pending[req_id] = (ev, slot)

        buf = bytearray(HOST_INPUT_HEADER.pack(req_id, len(chunk)))
        for item in chunk:
            itype = int(item.type)
            if itype == 0:  # INPUT_MOUSE
                mi = item.u.mi
                buf.extend(HOST_INPUT_ITEM.pack(
                    0,
                    int(mi.dwFlags) & 0xFFFFFFFF,
                    int(mi.dx),
                    int(mi.dy),
                    int(mi.mouseData) & 0xFFFFFFFF,
                ))
            elif itype == 1:  # INPUT_KEYBOARD
                ki = item.u.ki
                buf.extend(HOST_INPUT_ITEM.pack(
                    1,
                    int(ki.dwFlags) & 0xFFFFFFFF,
                    int(ki.wVk) & 0xFFFF,
                    int(ki.wScan) & 0xFFFF,
                    0,
                ))
            else:
                with self._lock:
                    self._pending.pop(req_id, None)
                raise ValueError(f"Unsupported Win32 INPUT type for host proxy: {itype}")

        try:
            self._writer.send(MSG_HOST_INPUT_INJECT, bytes(buf))
            if not ev.wait(timeout):
                raise RuntimeError("Timed out waiting for Playfast host SendInput proxy response")
        finally:
            with self._lock:
                self._pending.pop(req_id, None)

        if not slot:
            raise RuntimeError("Playfast host input proxy closed while waiting for SendInput response")

        sent, win32_err = slot[0]
        if sent == 0:
            if win32_err == 5:  # ERROR_ACCESS_DENIED
                raise RuntimeError("Playfast host denied input injection (remote mouse/keyboard control disabled)")
            raise RuntimeError(f"Playfast host SendInput proxy returned 0 (win32_err={win32_err})")


def _rewrite_playfast_uipi_error(err: str) -> str:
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


def _register_roi_bounds(
    roi_bounds: tuple[int, int, int, int],
    monitor_bounds: tuple[int, int, int, int],
) -> None:
    if roi_bounds == monitor_bounds:
        return
    if len(_ROI_BOUNDS_TO_MONITOR) >= 128 and roi_bounds not in _ROI_BOUNDS_TO_MONITOR:
        _ROI_BOUNDS_TO_MONITOR.pop(next(iter(_ROI_BOUNDS_TO_MONITOR)))
    _ROI_BOUNDS_TO_MONITOR[roi_bounds] = monitor_bounds


def _record_cmd_action_frame(cmd: Any, frame: Any) -> None:
    if cmd is None or frame is None:
        return
    key = id(cmd)
    if len(_CMD_ACTION_FRAMES) >= 256 and key not in _CMD_ACTION_FRAMES:
        _CMD_ACTION_FRAMES.pop(next(iter(_CMD_ACTION_FRAMES)))
    _CMD_ACTION_FRAMES[key] = frame


def compute_roi_bounds(
    args: dict[str, Any],
    ref_frame: Any,
    monitor_bounds: tuple[int, int, int, int],
) -> tuple[int, int, int, int]:
    """Compute a shift-clamped physical desktop `(crop_x, crop_y, crop_w, crop_h)` for `zoom`."""
    mon_x, mon_y, mon_w, mon_h = (
        int(monitor_bounds[0]),
        int(monitor_bounds[1]),
        max(2, int(monitor_bounds[2])),
        max(2, int(monitor_bounds[3])),
    )
    if (
        ref_frame is not None
        and getattr(ref_frame, "display_bounds", None) is not None
        and getattr(ref_frame, "width", 0) > 0
        and getattr(ref_frame, "height", 0) > 0
    ):
        rb = ref_frame.display_bounds
        ref_x, ref_y, ref_w, ref_h = int(rb[0]), int(rb[1]), max(1, int(rb[2])), max(1, int(rb[3]))
        fw, fh = max(1, int(ref_frame.width)), max(1, int(ref_frame.height))
    else:
        ref_x, ref_y, ref_w, ref_h = mon_x, mon_y, mon_w, mon_h
        fw, fh = mon_w, mon_h

    def _to_phys(vx: float, vy: float) -> tuple[int, int]:
        nx = max(0.0, min(1.0, float(vx) / max(1, fw - 1)))
        ny = max(0.0, min(1.0, float(vy) / max(1, fh - 1)))
        return (
            ref_x + int(round(nx * max(1, ref_w - 1))),
            ref_y + int(round(ny * max(1, ref_h - 1))),
        )

    min_w = min(mon_w, 360)
    min_h = min(mon_h, 240)
    if all(k in args for k in ("x1", "y1", "x2", "y2")):
        px1, py1 = _to_phys(float(args["x1"]), float(args["y1"]))
        px2, py2 = _to_phys(float(args["x2"]), float(args["y2"]))
        left, right = min(px1, px2), max(px1, px2)
        top, bottom = min(py1, py2), max(py1, py2)
        raw_w = max(1, right - left)
        raw_h = max(1, bottom - top)
        pad_x = max(24, int(round(raw_w * 0.08)))
        pad_y = max(24, int(round(raw_h * 0.08)))
        crop_w = min(mon_w, max(min_w, raw_w + 2 * pad_x))
        crop_h = min(mon_h, max(min_h, raw_h + 2 * pad_y))
        cx = (left + right) // 2
        cy = (top + bottom) // 2
    else:
        raw_x = float(args.get("x", args.get("cx", fw / 2.0)))
        raw_y = float(args.get("y", args.get("cy", fh / 2.0)))
        cx, cy = _to_phys(raw_x, raw_y)
        if args.get("r") is not None:
            r_val = max(20.0, float(args["r"]))
            phys_rx = int(round(r_val * (ref_w / float(max(1, fw)))))
            phys_ry = int(round(r_val * (ref_h / float(max(1, fh)))))
            crop_w = min(mon_w, max(min_w, phys_rx * 2))
            crop_h = min(mon_h, max(min_h, phys_ry * 2))
        else:
            crop_w = min(mon_w, max(640, min(960, int(round(mon_w * 0.38)))))
            crop_h = min(mon_h, max(420, min(600, int(round(mon_h * 0.52)))))

    crop_x = cx - crop_w // 2
    crop_y = cy - crop_h // 2
    if crop_x < mon_x:
        crop_x = mon_x
    if crop_y < mon_y:
        crop_y = mon_y
    if crop_x + crop_w > mon_x + mon_w:
        crop_x = max(mon_x, mon_x + mon_w - crop_w)
    if crop_y + crop_h > mon_y + mon_h:
        crop_y = max(mon_y, mon_y + mon_h - crop_h)
    crop_w = max(2, min(crop_w, mon_x + mon_w - crop_x))
    crop_h = max(2, min(crop_h, mon_y + mon_h - crop_y))
    return (crop_x, crop_y, crop_w, crop_h)


def remap_norm_to_monitor(
    nx: float,
    ny: float,
    frame_bounds: tuple[int, int, int, int] | None,
    monitor_bounds: tuple[int, int, int, int] | None,
) -> tuple[float, float]:
    """Map frame-local normalized `[0..1]` coordinates into full-monitor `[0..1]` coordinates."""
    cnx = max(0.0, min(1.0, float(nx)))
    cny = max(0.0, min(1.0, float(ny)))
    if (
        frame_bounds is None
        or monitor_bounds is None
        or tuple(frame_bounds) == tuple(monitor_bounds)
    ):
        return round(cnx, 4), round(cny, 4)
    bx, by, bw, bh = frame_bounds
    mx, my, mw, mh = monitor_bounds
    full_nx = ((bx - mx) + cnx * bw) / max(1.0, float(mw))
    full_ny = ((by - my) + cny * bh) / max(1.0, float(mh))
    return round(max(0.0, min(1.0, full_nx)), 4), round(max(0.0, min(1.0, full_ny)), 4)


def remap_point_between_frames(
    x: float,
    y: float,
    src_frame: Any,
    dst_frame: Any,
    *,
    coord_space: str = "pixel",
) -> tuple[int, int]:
    """Map a model coordinate `(x, y)` from `src_frame` into `dst_frame` through physical desktop pixels."""
    sb = getattr(src_frame, "display_bounds", None)
    db = getattr(dst_frame, "display_bounds", None)
    sfw = max(1, int(getattr(src_frame, "width", 1)))
    sfh = max(1, int(getattr(src_frame, "height", 1)))
    dfw = max(1, int(getattr(dst_frame, "width", 1)))
    dfh = max(1, int(getattr(dst_frame, "height", 1)))
    if sb is None or db is None:
        return int(round(float(x))), int(round(float(y)))
    ax, ay, aw, ah = int(sb[0]), int(sb[1]), max(1, int(sb[2])), max(1, int(sb[3]))
    px, py, pw, ph = int(db[0]), int(db[1]), max(1, int(db[2])), max(1, int(db[3]))
    if coord_space == "pixel":
        anx = max(0.0, min(1.0, float(x) / max(1, sfw - 1)))
        any_ = max(0.0, min(1.0, float(y) / max(1, sfh - 1)))
    else:
        anx = max(0.0, min(1.0, float(x) / 1000.0))
        any_ = max(0.0, min(1.0, float(y) / 1000.0))
    phys_x = ax + max(0, min(aw - 1, int(round(anx * max(1, aw - 1)))))
    phys_y = ay + max(0, min(ah - 1, int(round(any_ * max(1, ah - 1)))))
    pnx = max(0.0, min(1.0, float(phys_x - px) / max(1, pw - 1)))
    pny = max(0.0, min(1.0, float(phys_y - py) / max(1, ph - 1)))
    if coord_space == "pixel":
        return int(round(pnx * max(1, dfw - 1))), int(round(pny * max(1, dfh - 1)))
    return int(round(pnx * 1000.0)), int(round(pny * 1000.0))


def crop_windows_image_roi(
    raw_image: Any,
    roi_bounds: tuple[int, int, int, int],
    *,
    max_edge: int,
) -> tuple[Any, tuple[int, int, int, int]]:
    """Crop a 1:1 native-pixel `WindowsScreenImage` to `roi_bounds` and return `(cropped_image, monitor_bounds)`."""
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


def capture_windows_roi_image(
    *,
    display_target: str,
    roi_bounds: tuple[int, int, int, int],
    max_edge: int,
) -> tuple[Any, tuple[int, int, int, int]]:
    from skydive_agent.actions.windows_executor import capture_windows_image

    raw_image = capture_windows_image(max_edge=0, display_target=display_target)
    return crop_windows_image_roi(raw_image, roi_bounds, max_edge=max_edge)


def _format_roi_memory_note(text: str, frame: Any, extra_frames: list[Any] | None) -> str:
    active_fr = extra_frames[-1] if extra_frames else frame
    if active_fr is None or "Zoomed 1:1 ROI active" in text:
        return text
    db = getattr(active_fr, "display_bounds", None)
    if db is None:
        return text
    b_key = (int(db[0]), int(db[1]), int(db[2]), int(db[3]))
    mon = _ROI_BOUNDS_TO_MONITOR.get(b_key)
    if mon is None or b_key == mon:
        return text
    bx, by, bw, bh = b_key
    mx, my, mw, mh = mon
    fw = max(1, int(getattr(active_fr, "width", bw)))
    fh = max(1, int(getattr(active_fr, "height", bh)))
    note = (
        f"Zoomed 1:1 ROI active (desktop region [{bx - mx}, {by - my}, {bw}x{bh}] of {mw}x{mh}): "
        f"click/drag using THIS cropped image's coordinates (0..{fw}, 0..{fh}) directly "
        "(view auto-restores to full screen after click), or emit `zoom_out` to return to full screen without clicking.\n"
    )
    for marker in ("Screenshot resolution:", "Coordinates:"):
        idx = text.find(marker)
        if idx >= 0:
            nl = text.find("\n", idx)
            if nl >= 0:
                return text[: nl + 1] + note + text[nl + 1 :]
    return text + ("\n" if not text.endswith("\n") else "") + note


def _sanitize_no_proxy_env() -> None:
    """httpx rejects bracketed IPv6 literals like `[::1]` in NO_PROXY (commonly added by Clash/system proxies)."""
    for _k in ("NO_PROXY", "no_proxy"):
        _v = os.environ.get(_k)
        if _v and "[::1]" in _v:
            os.environ[_k] = ",".join(p for p in (x.strip() for x in _v.split(",")) if p and p != "[::1]")


def _install_upstream_roi_hooks() -> None:
    """Extend unmodified upstream MiniSkydive in memory with `zoom` / `zoom_out` 1:1 ROI inspection."""
    global _ROI_HOOKS_INSTALLED
    _sanitize_no_proxy_env()
    if _ROI_HOOKS_INSTALLED:
        return

    import skydive_agent.actions as actions_pkg
    import skydive_agent.actions.parser as parser_mod
    import skydive_agent.agent.prompts as prompts_mod
    import skydive_agent.agent.runtime as runtime_mod
    import skydive_agent.api.skydive_session as session_mod
    import skydive_agent.context.memory as memory_mod
    from skydive_agent.types import ActionCommand, ActionResult

    # 1. Inject `zoom` / `zoom_out` syntax & rules into the shared immutable System Prompt template.
    cmd_anchor = "     drag X1 Y1 X2 Y2\n"
    cmd_addition = (
        "     zoom X1 Y1 X2 Y2   (or `zoom CX CY`: inspect a crisp 1:1 native-pixel close-up of a screen region when small text, dense tabs/cards, or tiny icons are hard to read; zero OS clicks)\n"
        "     zoom_out           (exit zoomed close-up back to full-screen view without clicking)\n"
    )
    if "zoom X1 Y1 X2 Y2" not in prompts_mod._SYSTEM_PROMPT_TEMPLATE and cmd_anchor in prompts_mod._SYSTEM_PROMPT_TEMPLATE:
        prompts_mod._SYSTEM_PROMPT_TEMPLATE = prompts_mod._SYSTEM_PROMPT_TEMPLATE.replace(
            cmd_anchor, cmd_anchor + cmd_addition, 1
        )

    rule_anchor = 'Once the updated screenshot confirms the goal is achieved, emit `done "brief summary"` (with an optional `say "..."`).\n'
    rule_addition = (
        "   - **Close-Up Inspection & Local Clicking (`zoom` / `zoom_out`)**: Whenever small text, server/menu cards, dense lists/tabs, or tiny buttons/icons look blurry or ambiguous on the full-screen overview, do NOT guess blind coordinates and do NOT use `escalate` / `run_bash` / Paint to crop screenshots — emit `zoom X1 Y1 X2 Y2` around the target area (or `zoom CX CY` centered on it) as your single action. On the next turn you will receive a crisp 1:1 native-pixel close-up of that region: click directly using that close-up's `(0..W, 0..H)` coordinates (pointer clicks automatically restore full-screen on the following confirmation screenshot), or emit `zoom_out` to return to full-screen without clicking.\n"
    )
    if "Close-Up Inspection & Local Clicking" not in prompts_mod._SYSTEM_PROMPT_TEMPLATE and rule_anchor in prompts_mod._SYSTEM_PROMPT_TEMPLATE:
        prompts_mod._SYSTEM_PROMPT_TEMPLATE = prompts_mod._SYSTEM_PROMPT_TEMPLATE.replace(
            rule_anchor, rule_anchor + rule_addition, 1
        )

    reflect_anchor = "switch to a cleaner strategy toward the main goal."
    reflect_addition = " When small UI text or dense controls are too small to read reliably on the overview screenshot, instruct the fast executor to run `zoom X1 Y1 X2 Y2` first instead of `run_bash` image cropping."
    if "run `zoom X1 Y1 X2 Y2` first" not in prompts_mod._SYSTEM_PROMPT_TEMPLATE and reflect_anchor in prompts_mod._SYSTEM_PROMPT_TEMPLATE:
        prompts_mod._SYSTEM_PROMPT_TEMPLATE = prompts_mod._SYSTEM_PROMPT_TEMPLATE.replace(
            reflect_anchor, reflect_anchor + reflect_addition, 1
        )
    prompts_mod.SHARED_SYSTEM_PROMPT = prompts_mod.build_system_prompt("macos")

    # 2. Extend streaming line parser & DSML fallback with `zoom` and `zoom_out`.
    orig_parse_action_line = parser_mod.parse_action_line
    orig_dsml_to_line = parser_mod._dsml_block_to_line

    def _patched_parse_action_line(raw_line: str) -> ActionCommand | None:
        cmd = orig_parse_action_line(raw_line)
        if cmd is not None:
            v_low = cmd.verb.lower()
            if v_low in ("zoom", "zoom_in"):
                norm_args = dict(cmd.args)
                if "cx" in norm_args and "x" not in norm_args:
                    norm_args["x"] = norm_args.pop("cx")
                if "cy" in norm_args and "y" not in norm_args:
                    norm_args["y"] = norm_args.pop("cy")
                return ActionCommand(verb="zoom", args=norm_args, raw=cmd.raw)
            if v_low in ("zoom_out", "unzoom"):
                return ActionCommand(verb="zoom_out", args={}, raw=cmd.raw)
            return cmd

        line = parser_mod._clean_line(raw_line)
        if not line or line.startswith("#") or line.startswith("```"):
            return None
        parts = line.split(None, 1)
        if not parts:
            return None
        verb = parts[0].lower()
        body = parts[1].strip() if len(parts) == 2 else ""
        if verb in ("zoom_out", "unzoom"):
            return ActionCommand(verb="zoom_out", args={}, raw=line)
        if verb in ("zoom", "zoom_in"):
            if body.lower() in ("out", "reset", "full", "off", "exit"):
                return ActionCommand(verb="zoom_out", args={}, raw=line)
            cleaned_body = re.sub(r"->|→", " ", body)
            nums = [
                tok.strip("()[]")
                for tok in re.split(r"[\s,;，]+", cleaned_body)
                if tok.strip("()[]")
            ]
            try:
                if len(nums) >= 4:
                    x1, y1 = parser_mod._parse_xy(nums[0], nums[1])
                    x2, y2 = parser_mod._parse_xy(nums[2], nums[3])
                    return ActionCommand(
                        verb="zoom",
                        args={"x1": min(x1, x2), "y1": min(y1, y2), "x2": max(x1, x2), "y2": max(y1, y2)},
                        raw=line,
                    )
                if len(nums) in (2, 3):
                    cx, cy = parser_mod._parse_xy(nums[0], nums[1])
                    z_args: dict[str, Any] = {"x": cx, "y": cy}
                    if len(nums) == 3:
                        z_args["r"] = max(20, min(3840, int(round(float(nums[2])))))
                    return ActionCommand(verb="zoom", args=z_args, raw=line)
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
        if v in ("zoom_out", "unzoom"):
            return "zoom_out"
        if v in ("zoom", "zoom_in"):
            if all(k in params for k in ("x1", "y1", "x2", "y2")):
                return f"zoom {params['x1']} {params['y1']} {params['x2']} {params['y2']}"
            x_val = params.get("x", params.get("cx"))
            y_val = params.get("y", params.get("cy"))
            if x_val is not None and y_val is not None:
                if "r" in params:
                    return f"zoom {x_val} {y_val} {params['r']}"
                return f"zoom {x_val} {y_val}"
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

    # 3. Extend wire command translator & record action reference frames for crosshair mapping.
    orig_translate = session_mod.translate_command_to_skydive
    orig_wire_execute = session_mod._SkydiveWireExecutor.execute

    def _patched_translate(
        cmd: ActionCommand,
        frame: Any,
        *,
        display_id: int = 0,
        coord_space: str = "normalized",
        model_frame: Any = None,
    ) -> tuple[str | None, dict[str, Any] | None]:
        verb = cmd.verb.lower()
        if verb in ("zoom_out", "unzoom"):
            return "zoom_out", None
        if verb in ("zoom", "zoom_in"):
            args = cmd.args
            w, h = session_mod._frame_size(frame)
            src_w = model_frame.width if model_frame and getattr(model_frame, "width", 0) > 0 else w
            src_h = model_frame.height if model_frame and getattr(model_frame, "height", 0) > 0 else h

            def _px(nx: Any, ny: Any) -> tuple[int, int]:
                if coord_space == "pixel":
                    sx = float(nx) * (w / float(src_w)) if src_w != w else float(nx)
                    sy = float(ny) * (h / float(src_h)) if src_h != h else float(ny)
                    return max(0, min(w - 1, int(round(sx)))), max(0, min(h - 1, int(round(sy))))
                return session_mod._pixel(float(nx), w, coord_space), session_mod._pixel(float(ny), h, coord_space)

            if all(k in args for k in ("x1", "y1", "x2", "y2")):
                px1, py1 = _px(args["x1"], args["y1"])
                px2, py2 = _px(args["x2"], args["y2"])
                lx1, lx2 = min(px1, px2), max(px1, px2)
                ly1, ly2 = min(py1, py2), max(py1, py2)
                cx, cy = (lx1 + lx2) // 2, (ly1 + ly2) // 2
                return f"zoom {lx1} {ly1} {lx2} {ly2}", {"x": cx, "y": cy, "display": display_id}

            px, py = _px(args.get("x", args.get("cx", w // 2)), args.get("y", args.get("cy", h // 2)))
            if args.get("r") is not None:
                raw_r = float(args["r"])
                if coord_space == "pixel":
                    r_px = max(20, int(round(raw_r * (w / float(max(1, src_w))))))
                else:
                    r_px = max(20, int(round((raw_r / 1000.0) * max(w, h))))
                return f"zoom {px} {py} {r_px}", {"x": px, "y": py, "display": display_id}
            return f"zoom {px} {py}", {"x": px, "y": py, "display": display_id}
        return orig_translate(
            cmd,
            frame,
            display_id=display_id,
            coord_space=coord_space,
            model_frame=model_frame,
        )

    async def _patched_wire_execute(self_exec: Any, cmd: ActionCommand, frame: Any) -> Any:
        use_frame = self_exec._session.latest_app_frame or frame
        _record_cmd_action_frame(cmd, use_frame)
        return await orig_wire_execute(self_exec, cmd, frame)

    session_mod.translate_command_to_skydive = _patched_translate
    session_mod._SkydiveWireExecutor.execute = _patched_wire_execute

    # 4. Remap post-action red crosshair when a zoomed ROI click auto-restores to full-screen.
    orig_annotate = runtime_mod.SkyDiveRuntime._annotate_pointer_marker

    def _patched_annotate_pointer_marker(
        frame: Any,
        step_results: list[Any],
        *,
        coord_space: str = "pixel",
    ) -> tuple[Any, tuple[int, int] | None]:
        if frame is None or getattr(frame, "display_bounds", None) is None:
            return orig_annotate(frame, step_results, coord_space=coord_space)

        remapped: list[Any] = []
        changed = False
        for r in step_results:
            act_fr = _CMD_ACTION_FRAMES.get(id(r.command))
            if (
                act_fr is None
                or getattr(act_fr, "display_bounds", None) is None
                or (
                    act_fr.display_bounds == frame.display_bounds
                    and (act_fr.width, act_fr.height) == (frame.width, frame.height)
                )
            ):
                remapped.append(r)
                continue
            a = dict(r.command.args)
            did_map = False
            if "x" in a and "y" in a:
                a["x"], a["y"] = remap_point_between_frames(
                    a["x"], a["y"], act_fr, frame, coord_space=coord_space
                )
                did_map = True
            if "x1" in a and "y1" in a and "x2" in a and "y2" in a:
                a["x1"], a["y1"] = remap_point_between_frames(
                    a["x1"], a["y1"], act_fr, frame, coord_space=coord_space
                )
                a["x2"], a["y2"] = remap_point_between_frames(
                    a["x2"], a["y2"], act_fr, frame, coord_space=coord_space
                )
                did_map = True
            if not did_map:
                remapped.append(r)
                continue
            changed = True
            mapped_cmd = ActionCommand(verb=r.command.verb, args=a, raw=r.command.raw)
            remapped.append(
                ActionResult(
                    command=mapped_cmd,
                    ok=r.ok,
                    error=r.error,
                    elapsed_ms=r.elapsed_ms,
                    simulated=r.simulated,
                )
            )
        return orig_annotate(frame, remapped if changed else step_results, coord_space=coord_space)

    runtime_mod.SkyDiveRuntime._annotate_pointer_marker = staticmethod(_patched_annotate_pointer_marker)

    # 5. Annotate ROI user turns in SharedKVCacheMemory32K (pure append-only -> 100% KV-cache safe).
    orig_append_user = memory_mod.SharedKVCacheMemory32K.append_user
    orig_ephemeral_user = memory_mod.SharedKVCacheMemory32K.messages_with_ephemeral_user

    def _patched_append_user(
        self_mem: Any,
        text: str,
        *,
        frame: Any = None,
        extra_frames: list[Any] | None = None,
        tag: str = "",
        pinned: bool = False,
        ts: float | None = None,
    ) -> bool:
        enriched = _format_roi_memory_note(text, frame, extra_frames)
        return orig_append_user(
            self_mem,
            enriched,
            frame=frame,
            extra_frames=extra_frames,
            tag=tag,
            pinned=pinned,
            ts=ts,
        )

    def _patched_ephemeral_user(
        self_mem: Any,
        text: str,
        *,
        frame: Any = None,
        extra_frames: list[Any] | None = None,
        ts: float | None = None,
    ) -> list[dict[str, Any]]:
        enriched = _format_roi_memory_note(text, frame, extra_frames)
        return orig_ephemeral_user(
            self_mem,
            enriched,
            frame=frame,
            extra_frames=extra_frames,
            ts=ts,
        )

    memory_mod.SharedKVCacheMemory32K.append_user = _patched_append_user
    memory_mod.SharedKVCacheMemory32K.messages_with_ephemeral_user = _patched_ephemeral_user

    # 6. Delegate `open_app` / `open_url` to the Windows Desktop Shell (`explorer.exe` via Shell.Application COM)
    #    so user apps/games (e.g. WeGame, League of Legends, browsers) live under Explorer's process tree
    #    and never die when `host_bridge.py` exits on remote disconnect.
    if sys.platform == "win32":
        import subprocess
        import skydive_agent.actions.windows_executor as win_mod

        orig_open_app = win_mod.WindowsExecutor._open_app
        orig_open_url = win_mod.WindowsExecutor._open_url

        def _shell_open_detached(target: str) -> bool:
            ps_script = (
                "$t = $env:PF_SHELL_OPEN_TARGET; "
                "if (-not $t) { exit 1 }; "
                "(New-Object -ComObject Shell.Application).ShellExecute($t)"
            )
            env = dict(os.environ)
            env["PF_SHELL_OPEN_TARGET"] = target
            flags = getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000) | getattr(
                subprocess, "CREATE_BREAKAWAY_FROM_JOB", 0x01000000
            )
            for create_flags in (flags, getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000)):
                try:
                    r = subprocess.run(
                        ["powershell.exe", "-NoProfile", "-NonInteractive", "-WindowStyle", "Hidden", "-Command", ps_script],
                        env=env,
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                        timeout=6.0,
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
                import shutil
                target = shutil.which(mapped)
                if not target and not mapped.lower().endswith(".exe"):
                    target = shutil.which(mapped + ".exe")
                if not target:
                    target = win_mod._find_windows_shortcut(mapped) or win_mod._find_windows_shortcut(cleaned)
                launch_target = target or mapped
            opened = await asyncio.to_thread(_shell_open_detached, launch_target)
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
            opened = await asyncio.to_thread(_shell_open_detached, url)
            if not opened:
                await orig_open_url(self_ex, raw_url)
                return
            if self_ex.app_open_wait_ms > 0:
                await asyncio.sleep(self_ex.app_open_wait_ms / 1000.0)

        win_mod.WindowsExecutor._open_app = _patched_open_app
        win_mod.WindowsExecutor._open_url = _patched_open_url

    _ROI_HOOKS_INSTALLED = True


def _compute_masked_screen_diff(prev_gray: Any, gray: Any) -> float:
    import numpy as np
    if prev_gray is None or prev_gray.shape != gray.shape:
        return 1.0
    h, w = gray.shape
    mask = np.ones((h, w), dtype=bool)
    taskbar_y = max(1, int(h * 0.92))
    mask[taskbar_y:, :] = False
    changed = (np.abs(gray - prev_gray) >= 14) & mask
    return float(np.sum(changed)) / float(max(1, int(np.sum(mask))))


class HostScreenCapture:
    def __init__(self) -> None:
        self._gray: Any = None
        self._source: Any = None
        self._last_emit = 0.0

    def reset(self) -> None:
        self._gray = None
        self._source = None
        self._last_emit = 0.0

    def capture_if_changed(
        self,
        *,
        max_edge: int,
        jpeg_quality: int,
        display_target: str,
        roi_bounds: tuple[int, int, int, int] | None = None,
    ):
        import numpy as np
        from skydive_agent.actions.windows_executor import capture_windows_image

        if roi_bounds is not None:
            image, mon_bounds = capture_windows_roi_image(
                display_target=display_target,
                roi_bounds=roi_bounds,
                max_edge=max_edge,
            )
            eff_quality = max(int(jpeg_quality), 82)
        else:
            image = capture_windows_image(max_edge=max_edge, display_target=display_target)
            mon_bounds = image.display_bounds
            eff_quality = jpeg_quality
        source = (image.display_id, image.display_bounds, image.rgb.size)
        gray = np.asarray(image.rgb.convert("L").resize((64, 36)), dtype=np.int16)
        ratio = _compute_masked_screen_diff(self._gray if source == self._source else None, gray)
        now = time.monotonic()
        if ratio < 0.005 and now - self._last_emit < 2.0:
            return None
        frame = image.encode(jpeg_quality=eff_quality)
        self._source, self._gray, self._last_emit = source, gray, now
        return frame, ratio, mon_bounds


def _parse_wire_action(line: str, target: Any):
    from skydive_agent.actions.parser import parse_action_line

    if line.startswith("{") or (target is not None and not isinstance(target, dict)):
        return None
    try:
        parsed = parse_action_line(line)
    except (ValueError, OverflowError):
        return None
    if parsed is None or parsed.verb not in _WIRE_ACTIONS:
        return None
    if parsed.verb in ("press", "hotkey") and not parsed.args.get("keys"):
        return None
    return parsed


class BridgeWebSocket:
    """In-memory WebSocket adapter connecting upstream SkydiveAppSession to Playfast Host."""

    def __init__(self, on_server_text: Any) -> None:
        self._incoming: asyncio.Queue[dict[str, Any]] = asyncio.Queue()
        self._on_server_text = on_server_text
        self._closed = False

    async def accept(self) -> None:
        return

    async def receive(self) -> dict[str, Any]:
        return await self._incoming.get()

    async def send_text(self, text: str) -> None:
        if not self._closed:
            await self._on_server_text(text)

    async def send_bytes(self, data: bytes) -> None:
        return

    async def close(self, code: int = 1000) -> None:
        if not self._closed:
            self._closed = True
            await self._incoming.put({"type": "websocket.disconnect", "code": code})

    async def push_text(self, text: str) -> None:
        if not self._closed:
            await self._incoming.put({"type": "websocket.receive", "text": text})

    async def push_bytes(self, data: bytes) -> None:
        if not self._closed:
            await self._incoming.put({"type": "websocket.receive", "bytes": data})


class HostBridge:
    def __init__(
        self,
        upstream_src: Path,
        writer: PipeWriter,
        *,
        host_input_proxy: bool = False,
        voice_pack_dir: Path | None = None,
    ) -> None:
        self.upstream_src = upstream_src
        self.writer = writer
        self.host_input_proxy_enabled = bool(host_input_proxy)
        self.voice_pack_dir = voice_pack_dir
        self.input_proxy = HostInputProxy(writer) if self.host_input_proxy_enabled else None
        self.t0 = time.monotonic()
        self.frame_seq = 0
        self.audio_seq = 0
        self.frame_lock = asyncio.Lock()
        self.latest_frame: Any = None
        self._recent_frames: deque[Any] = deque(maxlen=32)
        self.latest_monitor_bounds: tuple[int, int, int, int] | None = None
        self.active_roi: tuple[int, int, int, int] | None = None
        self._roi_exit_pending_at = 0.0
        self.live_on = False
        self.live_event = asyncio.Event()
        self.stop_event = asyncio.Event()
        self.playfast_display = ""
        self.user_display_target = "auto"
        self.max_edge = 1280
        self.jpeg_quality = 58
        self.virtual_cursor = True
        self.app: Any = None
        self.rpc_client: Any = None
        self.ws: BridgeWebSocket | None = None
        self.session: Any = None
        self.executor: Any = None
        self.screen_capture = HostScreenCapture()

    def effective_display_target(self) -> str:
        if self.user_display_target and self.user_display_target.lower() != "auto":
            return self.user_display_target
        if self.playfast_display:
            return self.playfast_display
        return "auto"

    def _reset_roi_state(self) -> None:
        self.active_roi = None
        self._roi_exit_pending_at = 0.0
        self.screen_capture.reset()

    def _sync_executor_display(self) -> None:
        target = self.effective_display_target()
        if self.executor is not None:
            self.executor.display_target = target
        if self.app is not None:
            rt = self.app.state.runtime
            rt.cfg.agent.display_target = target
            if self.session is not None:
                self.session.runtime.cfg.agent.display_target = target
        self._reset_roi_state()
        self.latest_frame = None
        self._recent_frames.clear()
        self.latest_monitor_bounds = None

    def _frame_norm_to_monitor(self, nx: float, ny: float, f_ref: Any = None) -> tuple[float, float]:
        ref = f_ref if f_ref is not None else self.latest_frame
        fb = getattr(ref, "display_bounds", None) if ref is not None else None
        mon = self.latest_monitor_bounds
        if fb is not None and mon is None:
            b_tup = (int(fb[0]), int(fb[1]), int(fb[2]), int(fb[3]))
            mon = _ROI_BOUNDS_TO_MONITOR.get(b_tup, b_tup)
        return remap_norm_to_monitor(nx, ny, fb, mon)

    def _remap_ui_overlay_event(self, msg: dict[str, Any]) -> str | None:
        """Remap upstream overlay coordinates (`cursor.move`, `touch.ripple`, `ink.draw`) onto full-monitor `[0..1]`."""
        etype = msg.get("type", "")
        d = msg.get("data")
        if not isinstance(d, dict):
            return None

        if etype in ("cursor.move", "touch.ripple"):
            if "nx" not in d or "ny" not in d:
                return None
            nx, ny = self._frame_norm_to_monitor(float(d["nx"]), float(d["ny"]))
            if nx == d.get("nx") and ny == d.get("ny"):
                return None
            d["nx"], d["ny"] = nx, ny
            return json.dumps(msg, ensure_ascii=False, separators=(",", ":"))

        if etype == "ink.draw":
            params = d.get("params") if isinstance(d.get("params"), dict) else {}
            shape = str(d.get("shape") or "").strip().lower()
            changed = False
            for k_src, k_dst in (("text", "text"), ("width", "width"), ("bg", "bg")):
                if k_dst not in d and k_src in params:
                    d[k_dst] = params[k_src]
                    changed = True
            if shape in ("clear", "caption"):
                return json.dumps(msg, ensure_ascii=False, separators=(",", ":")) if changed else None

            fw = max(1.0, float(d.get("frame_width") or params.get("frame_w") or 1000.0))
            fh = max(1.0, float(d.get("frame_height") or params.get("frame_h") or 1000.0))
            raw_pts = d.get("points") if isinstance(d.get("points"), list) else params.get("points")
            if isinstance(raw_pts, list):
                mapped_pts: list[list[float]] = []
                for pt in raw_pts:
                    if isinstance(pt, (list, tuple)) and len(pt) >= 2:
                        px, py = float(pt[0]), float(pt[1])
                        lnx = px / fw if (px > 1.5 or py > 1.5) else px
                        lny = py / fh if (px > 1.5 or py > 1.5) else py
                        mnx, mny = self._frame_norm_to_monitor(lnx, lny)
                        mapped_pts.append([mnx, mny])
                d["points"] = mapped_pts
                d["frame_width"] = 1.0
                d["frame_height"] = 1.0
                changed = True

            if ("x" in d and "y" in d) or ("x" in params and "y" in params):
                px = float(d.get("x", params.get("x", 0.0)))
                py = float(d.get("y", params.get("y", 0.0)))
                lnx = px / fw if (px > 1.5 or py > 1.5) else px
                lny = py / fh if (px > 1.5 or py > 1.5) else py
                mnx, mny = self._frame_norm_to_monitor(lnx, lny)
                d["x"], d["y"] = mnx, mny
                d["frame_width"] = 1.0
                d["frame_height"] = 1.0
                changed = True

            return json.dumps(msg, ensure_ascii=False, separators=(",", ":")) if changed else None

        return None

    async def _capture_current_frame(self) -> tuple[Any, tuple[int, int, int, int]]:
        from skydive_agent.actions.windows_executor import capture_windows_image

        roi = self.active_roi
        target = self.effective_display_target()
        if roi is not None:
            image, mon_bounds = await asyncio.to_thread(
                capture_windows_roi_image,
                display_target=target,
                roi_bounds=roi,
                max_edge=self.max_edge,
            )
            frame = image.encode(jpeg_quality=max(self.jpeg_quality, 82), seq=0)
            return frame, mon_bounds

        image = await asyncio.to_thread(
            capture_windows_image,
            max_edge=self.max_edge,
            display_target=target,
        )
        frame = image.encode(jpeg_quality=self.jpeg_quality, seq=0)
        return frame, image.display_bounds

    async def publish_frame(
        self,
        frame: Any,
        event_type: str,
        *,
        monitor_bounds: tuple[int, int, int, int] | None = None,
        **extra: Any,
    ) -> None:
        assert self.ws is not None
        async with self.frame_lock:
            self.frame_seq += 1
            frame = replace(frame, seq=self.frame_seq)
            eff_mon = monitor_bounds or getattr(frame, "display_bounds", None)
            if eff_mon is not None:
                eff_mon_t = (int(eff_mon[0]), int(eff_mon[1]), int(eff_mon[2]), int(eff_mon[3]))
                self.latest_monitor_bounds = eff_mon_t
                fb = getattr(frame, "display_bounds", None)
                if fb is not None:
                    fb_t = (int(fb[0]), int(fb[1]), int(fb[2]), int(fb[3]))
                    if fb_t != eff_mon_t:
                        _register_roi_bounds(fb_t, eff_mon_t)
            await self.ws.push_bytes(
                MEDIA_HEADER.pack(1, time.monotonic() - self.t0, frame.seq) + frame.jpeg_bytes
            )
            self.latest_frame = frame
            self._recent_frames.append(replace(frame, jpeg_bytes=b""))
            await self.ws.push_text(json.dumps({
                "type": event_type,
                "data": {**extra, "seq": frame.seq},
            }))

    def _lookup_frame(self, frame_seq: int | str | None) -> Any:
        if frame_seq is None:
            return self.latest_frame
        key = str(frame_seq)
        for fr in reversed(self._recent_frames):
            if str(getattr(fr, "seq", "")) == key:
                return fr
        if self.latest_frame is not None and str(getattr(self.latest_frame, "seq", "")) == key:
            return self.latest_frame
        return None

    async def upload_fresh_baseline(self) -> None:
        try:
            frame, mon_bounds = await self._capture_current_frame()
        except Exception as exc:
            print(f"[BRIDGE] Baseline capture failed: {exc}", flush=True)
            return
        bounds = list(frame.display_bounds) if frame.display_bounds else [0, 0, frame.width, frame.height]
        disp_id = int(frame.display_id) if str(frame.display_id or "").isdigit() else 1
        await self.publish_frame(
            frame,
            "media.frame.meta",
            monitor_bounds=mon_bounds,
            display=disp_id,
            display_bounds=bounds,
            width=frame.width,
            height=frame.height,
            change_ratio=0.0,
        )

    async def _on_server_text(self, raw_text: str) -> None:
        try:
            msg = json.loads(raw_text)
        except Exception:
            return
        etype = msg.get("type", "")
        d = msg.get("data") or {}

        # Host-local responsibilities (identical to upstream windows/miniskydive_win.py):
        if etype == "media.frame.request":
            asyncio.create_task(self._handle_frame_request(str(d.get("request_id", ""))))
            return
        if etype == "computer.commands":
            asyncio.create_task(self._handle_commands(d.get("cmds") or [], default_frame_seq=d.get("frame_seq")))
            return

        if etype == "live.state":
            self.live_on = bool(d.get("on", False))
            self.live_event.set()
        elif etype == "display.target.updated":
            dt = str(d.get("display_target") or "auto").strip() or "auto"
            self.user_display_target = dt
            self._sync_executor_display()
        elif etype == "task.outcome":
            if self.active_roi is not None:
                self._reset_roi_state()
                asyncio.create_task(self.upload_fresh_baseline())

        remapped_text = self._remap_ui_overlay_event(msg)
        out_bytes = (remapped_text if remapped_text is not None else raw_text).encode("utf-8")
        self.writer.send(MSG_WS_JSON, out_bytes)

    async def _handle_frame_request(self, req_id: str) -> None:
        assert self.ws is not None
        self._roi_exit_pending_at = 0.0
        try:
            fresh, mon_bounds = await self._capture_current_frame()
            disp_id = int(fresh.display_id) if str(fresh.display_id or "").isdigit() else 1
            await self.publish_frame(
                fresh,
                "media.frame.result",
                monitor_bounds=mon_bounds,
                request_id=req_id,
                ok=True,
                display=disp_id,
                display_bounds=list(fresh.display_bounds) if fresh.display_bounds else None,
            )
        except Exception:
            await self.ws.push_text(json.dumps({
                "type": "media.frame.result",
                "data": {"request_id": req_id, "ok": False},
            }))

    async def _handle_commands(self, cmds: list[Any], *, default_frame_seq: int | str | None = None) -> None:
        from skydive_agent.actions.windows_executor import resolve_windows_display

        assert self.ws is not None
        results: list[dict[str, Any]] = []
        need_refresh = False
        _POINTER_VERBS = ("move", "click", "double_click", "right_click", "drag", "scroll", "mouse_down", "mouse_up")
        for item in cmds:
            if not isinstance(item, dict):
                item = {}
            cid = item.get("cmd_id", "")
            line = str(item.get("line", ""))
            wire_norm = line.strip()
            if wire_norm.startswith("double "):
                wire_norm = "double_click " + wire_norm[7:]
            elif wire_norm.startswith("click ") and wire_norm.endswith(" right"):
                wire_norm = "right_click " + wire_norm[6:-6].strip()
            parsed = _parse_wire_action(wire_norm, item.get("target"))
            ok = parsed is not None or wire_norm == 'done ""'
            err: str | None = None if ok else "unsupported_command"
            t_exec0 = time.perf_counter()
            if parsed is not None:
                if parsed.verb == "zoom":
                    try:
                        mon = self.latest_monitor_bounds
                        if mon is None:
                            mi = resolve_windows_display(self.effective_display_target())
                            mon = (int(mi["left"]), int(mi["top"]), int(mi["width"]), int(mi["height"]))
                            self.latest_monitor_bounds = mon
                        self.active_roi = compute_roi_bounds(parsed.args, self.latest_frame, mon)
                        self._roi_exit_pending_at = 0.0
                        self.screen_capture.reset()
                        ok, err = True, None
                    except Exception as exc:
                        ok, err = False, f"zoom_failed: {exc}"
                elif parsed.verb == "zoom_out":
                    self._reset_roi_state()
                    ok, err = True, None
                else:
                    tgt = item.get("target")
                    frame_seq = item.get("frame_seq", default_frame_seq if default_frame_seq is not None else item.get("seq"))
                    f_ref = self._lookup_frame(frame_seq) if parsed.verb in _POINTER_VERBS else self.latest_frame
                    exec_frame = f_ref
                    precheck_err: str | None = None
                    if parsed.verb in _POINTER_VERBS:
                        if f_ref is None or getattr(f_ref, "display_bounds", None) is None or f_ref.width <= 0 or f_ref.height <= 0:
                            precheck_err = "stale_frame"
                        elif tgt is not None and not isinstance(tgt, dict):
                            precheck_err = "display_mismatch"
                        elif isinstance(tgt, dict) and "display" in tgt and str(tgt["display"]) != str(f_ref.display_id):
                            precheck_err = "display_mismatch"
                        else:
                            # If f_ref is a zoomed 1:1 ROI frame, verify its parent monitor still exists and
                            # clear display_id before passing to upstream WindowsExecutor (whose display_mismatch
                            # check compares display_bounds strictly against full-monitor bounds).
                            fb = (
                                int(f_ref.display_bounds[0]),
                                int(f_ref.display_bounds[1]),
                                int(f_ref.display_bounds[2]),
                                int(f_ref.display_bounds[3]),
                            )
                            parent_mon = _ROI_BOUNDS_TO_MONITOR.get(fb)
                            if parent_mon is not None and parent_mon != fb:
                                cur_mon = resolve_windows_display(self.effective_display_target())
                                cur_bounds = (
                                    int(cur_mon["left"]),
                                    int(cur_mon["top"]),
                                    int(cur_mon["width"]),
                                    int(cur_mon["height"]),
                                )
                                if (f_ref.display_id and str(cur_mon["id"]) != str(f_ref.display_id)) or cur_bounds != parent_mon:
                                    precheck_err = "display_mismatch"
                                else:
                                    exec_frame = replace(f_ref, display_id="")
                    if precheck_err is not None:
                        ok, err = False, precheck_err
                    else:
                        if tgt and f_ref and f_ref.width > 0 and f_ref.height > 0:
                            local_nx = max(0.0, min(1.0, float(tgt.get("x", 0)) / float(f_ref.width)))
                            local_ny = max(0.0, min(1.0, float(tgt.get("y", 0)) / float(f_ref.height)))
                            nx, ny = self._frame_norm_to_monitor(local_nx, local_ny, f_ref)
                            if parsed.verb in ("click", "double_click", "right_click", "drag"):
                                self.writer.send_json(MSG_WS_JSON, {
                                    "type": "touch.ripple",
                                    "data": {"nx": round(nx, 4), "ny": round(ny, 4), "verb": parsed.verb},
                                })
                        self.executor.display_target = self.effective_display_target()
                        res = await self.executor.execute(parsed, exec_frame)
                        ok, err = res.ok, res.error
                        if ok and self.active_roi is not None and parsed.verb in ("click", "double_click", "right_click", "drag"):
                            self.active_roi = None
                            self._roi_exit_pending_at = time.monotonic()
                            self.screen_capture.reset()
                        if not ok and err and "Windows UIPI" in str(err):
                            err = _rewrite_playfast_uipi_error(str(err))
                            self.writer.send_json(MSG_WS_JSON, {
                                "type": "error",
                                "data": {"code": "uipi", "message": err},
                            })
                    if err in ("stale_frame", "display_mismatch"):
                        need_refresh = True
            exec_ms = round((time.perf_counter() - t_exec0) * 1000.0, 1)
            results.append({"cmd_id": cid, "ok": ok, "error": err, "exec_ms": exec_ms, "at": time.time()})
        await self.ws.push_text(json.dumps({
            "type": "computer.command.results",
            "data": {"results": results},
        }))
        if need_refresh:
            asyncio.create_task(self.upload_fresh_baseline())

    async def screen_loop(self) -> None:
        while not self.stop_event.is_set():
            if not self.live_on and self.latest_frame is not None:
                self.screen_capture.reset()
                self.live_event.clear()
                try:
                    await asyncio.wait_for(self.live_event.wait(), timeout=0.5)
                except asyncio.TimeoutError:
                    pass
                continue
            await asyncio.sleep(0.24)
            if self.stop_event.is_set():
                break
            if self._roi_exit_pending_at > 0.0:
                if (time.monotonic() - self._roi_exit_pending_at) < 1.2:
                    continue
                self._roi_exit_pending_at = 0.0
            try:
                if self.live_on:
                    roi = self.active_roi
                    sample = await asyncio.to_thread(
                        self.screen_capture.capture_if_changed,
                        max_edge=self.max_edge,
                        jpeg_quality=self.jpeg_quality,
                        display_target=self.effective_display_target(),
                        roi_bounds=roi,
                    )
                    if sample is None or not self.live_on:
                        continue
                    frame, ratio, mon_bounds = sample
                    bounds = list(frame.display_bounds) if frame.display_bounds else [0, 0, frame.width, frame.height]
                    disp_id = int(frame.display_id) if str(frame.display_id or "").isdigit() else 1
                    await self.publish_frame(
                        frame,
                        "media.frame.meta",
                        monitor_bounds=mon_bounds,
                        display=disp_id,
                        display_bounds=bounds,
                        width=frame.width,
                        height=frame.height,
                        change_ratio=round(ratio, 4),
                    )
                elif self.latest_frame is None:
                    await self.upload_fresh_baseline()
            except Exception:
                continue

    async def handle_rpc(self, raw_payload: bytes) -> None:
        try:
            req = json.loads(raw_payload.decode("utf-8"))
        except Exception:
            return
        req_id = req.get("id", 0)
        method = str(req.get("method") or "GET").upper()
        path = str(req.get("path") or "/health")
        if not path.startswith("/"):
            path = "/" + path
        body = req.get("body")
        try:
            if method == "GET":
                resp = await self.rpc_client.get(path)
            elif method == "POST":
                resp = await self.rpc_client.post(path, json=body if body is not None else {})
            elif method == "DELETE":
                resp = await self.rpc_client.delete(path)
            else:
                self.writer.send_json(MSG_RPC_RESPONSE, {"id": req_id, "status": 405, "body": {"error": "method not allowed"}})
                return
            try:
                resp_body = resp.json()
            except Exception:
                resp_body = {"text": resp.text}
            if path == "/v1/config" and resp.status_code == 200 and isinstance(resp_body, dict):
                cap = resp_body.get("capture") or {}
                if isinstance(cap.get("max_edge"), int):
                    self.max_edge = max(640, min(3840, cap["max_edge"]))
                if isinstance(cap.get("jpeg_quality"), int):
                    self.jpeg_quality = max(30, min(95, cap["jpeg_quality"]))
                if isinstance(resp_body.get("virtual_cursor"), bool):
                    self.virtual_cursor = resp_body["virtual_cursor"]
                if isinstance(resp_body.get("display_target"), str):
                    self.user_display_target = resp_body["display_target"].strip() or "auto"
                    self._sync_executor_display()
            self.writer.send_json(MSG_RPC_RESPONSE, {
                "id": req_id,
                "status": resp.status_code,
                "body": resp_body,
            })
        except Exception as exc:
            self.writer.send_json(MSG_RPC_RESPONSE, {
                "id": req_id,
                "status": 500,
                "body": {"error": f"{type(exc).__name__}: {exc}"},
            })

    async def handle_pipe_message(self, kind: int, payload: bytes) -> None:
        if kind == MSG_HOST_DISPLAY_SYNC:
            try:
                info = json.loads(payload.decode("utf-8"))
                self.playfast_display = str(info.get("device") or "").strip()
                self._sync_executor_display()
            except Exception:
                pass
            return

        if kind == MSG_RPC_REQUEST:
            asyncio.create_task(self.handle_rpc(payload))
            return

        if kind == MSG_WS_AUDIO:
            if self.ws is not None and payload:
                self.audio_seq += 1
                pkt = MEDIA_HEADER.pack(2, time.monotonic() - self.t0, self.audio_seq) + payload
                await self.ws.push_bytes(pkt)
            return

        if kind == MSG_WS_JSON:
            if self.ws is None:
                return
            text = payload.decode("utf-8", errors="replace")
            try:
                obj = json.loads(text)
            except Exception:
                return
            etype = obj.get("type", "")
            if etype == "input.text.append":
                self._reset_roi_state()
                await self.upload_fresh_baseline()
            elif etype == "live.start":
                self.live_on = True
                self.live_event.set()
            elif etype == "live.stop":
                self.live_on = False
                self.live_event.set()
            await self.ws.push_text(text)

    def _clear_secrets(self) -> None:
        if self.app is None:
            return
        rt = self.app.state.runtime
        sessions = self.app.state.sessions
        all_rts = [rt, *sessions._sessions.values(), *(s.runtime for s in sessions._app_sessions.values())]
        for r in all_rts:
            r.cfg.llm.api_key_value = ""
            r.cfg.llm.api_key_cleared = True
            r.cfg.asr.api_key_value = ""
            r.cfg.asr.api_key_cleared = True
            r.cfg.tts.api_key_value = ""
            r.cfg.tts.api_key_cleared = True

    async def run(self, raw_in: Any) -> int:
        _install_upstream_roi_hooks()
        import httpx
        from skydive_agent.actions.windows_executor import (
            WindowsExecutor,
            enable_windows_dpi_awareness,
            list_windows_displays,
        )
        from skydive_agent.api.server import create_app
        from skydive_agent.api.skydive_session import SkydiveAppSession
        from skydive_agent.config import load_config

        enable_windows_dpi_awareness()
        # httpx rejects bracketed IPv6 literals like `[::1]` in NO_PROXY (commonly added by Clash/system proxies).
        for _k in ("NO_PROXY", "no_proxy"):
            _v = os.environ.get(_k)
            if _v and "[::1]" in _v:
                os.environ[_k] = ",".join(p for p in (x.strip() for x in _v.split(",")) if p and p != "[::1]")

        cfg_path = self.upstream_src.parent / "config.toml"
        cfg = load_config(str(cfg_path) if cfg_path.is_file() else None)
        cfg.agent.device_target = "windows"
        cfg.agent.dry_run = False
        if self.voice_pack_dir is not None:
            models_dir = self.voice_pack_dir / "models"
            if models_dir.is_dir():
                cfg.asr.local_model_dir = str(models_dir)
        # Require controller-provided API keys over Playfast's encrypted channel.
        cfg.llm.api_key_value = ""
        cfg.llm.api_key_cleared = True

        self.max_edge = max(640, min(3840, int(cfg.agent.watch_max_edge)))
        self.jpeg_quality = max(30, min(95, int(cfg.agent.jpeg_quality)))
        self.virtual_cursor = bool(cfg.agent.virtual_cursor)

        import skydive_agent.actions.windows_executor as win_exec_mod

        self.app = create_app(cfg)
        if self.input_proxy is not None:
            # Host SYSTEM worker executes SendInput directly on the active input desktop,
            # so skip the child process's Medium-integrity UIPI pre-check without modifying upstream.
            win_exec_mod.check_windows_uipi_target = lambda px=None, py=None: (True, "")
            proxy = self.input_proxy

            class _HostProxiedWindowsExecutor(WindowsExecutor):
                def _send_inputs(self, items: list[Any]) -> None:
                    if not items or sys.platform != "win32":
                        return
                    proxy.send_inputs(items)

            # SkydiveAppSession wire lines (`computer.commands`) are already translated into frame pixels.
            self.executor = _HostProxiedWindowsExecutor(
                coord_space="pixel",
                display_target=self.effective_display_target(),
            )
        else:
            self.executor = WindowsExecutor(
                coord_space="pixel",
                display_target=self.effective_display_target(),
            )
        self.ws = BridgeWebSocket(self._on_server_text)
        self.session = SkydiveAppSession(self.ws, self.app.state.runtime)
        self.app.state.sessions.register_app_session(self.session)

        transport = httpx.ASGITransport(app=self.app)
        self.rpc_client = httpx.AsyncClient(transport=transport, base_url="http://127.0.0.1", timeout=60.0)

        # Boot upstream session with native capabilities (fresh_frame + virtual_cursor).
        disps = list_windows_displays()
        first_w = int(disps[0]["width"]) if disps else 1920
        first_h = int(disps[0]["height"]) if disps else 1080
        await self.ws.push_text(json.dumps({
            "type": "session.create",
            "id": "pf_hello",
            "ts": 0.0,
            "data": {
                "mode": "drive",
                "modes": ["drive", "dry-run"],
                "live": False,
                "capabilities": ["fresh_frame", "virtual_cursor"],
                "displays": [{
                    "id": 1,
                    "width_pt": first_w,
                    "height_pt": first_h,
                    "scale": 1.0,
                    "origin": [0, 0],
                }],
            },
        }))

        loop = asyncio.get_running_loop()
        in_queue: asyncio.Queue[tuple[int, bytes] | None] = asyncio.Queue()

        def stdin_thread() -> None:
            try:
                while True:
                    hdr = _read_exact(raw_in, PIPE_HEADER.size)
                    kind, length = PIPE_HEADER.unpack(hdr)
                    if length > MAX_PAYLOAD:
                        break
                    payload = _read_exact(raw_in, length) if length else b""
                    if kind == MSG_HOST_INPUT_RESULT:
                        if self.input_proxy is not None:
                            self.input_proxy.on_result(payload)
                        continue
                    loop.call_soon_threadsafe(in_queue.put_nowait, (kind, payload))
            except (EOFError, OSError):
                pass
            finally:
                if self.input_proxy is not None:
                    self.input_proxy.close()
                loop.call_soon_threadsafe(in_queue.put_nowait, None)

        reader_t = threading.Thread(target=stdin_thread, daemon=True)
        reader_t.start()

        session_task = asyncio.create_task(self.session.run())
        screen_task = asyncio.create_task(self.screen_loop())

        try:
            while True:
                item = await in_queue.get()
                if item is None:
                    break
                kind, payload = item
                await self.handle_pipe_message(kind, payload)
        finally:
            self.stop_event.set()
            self.live_event.set()
            if self.input_proxy is not None:
                self.input_proxy.close()
            self._clear_secrets()
            screen_task.cancel()
            if self.ws is not None:
                await self.ws.close()
            try:
                await asyncio.wait_for(session_task, timeout=1.0)
            except Exception:
                session_task.cancel()
            try:
                self.app.state.sessions.unregister_app_session(self.session.session_id)
                await asyncio.wait_for(self.app.state.sessions.aclose_all(), timeout=1.0)
                await asyncio.wait_for(self.rpc_client.aclose(), timeout=1.0)
            except Exception:
                pass
            await asyncio.gather(screen_task, session_task, return_exceptions=True)
        # Ensure background ASR prewarm / thread-pool tasks never block clean disconnect exit.
        sys.stderr.flush()
        os._exit(0)


def main() -> int:
    raw_in, raw_out = _setup_stdio()
    parser = argparse.ArgumentParser(description="Playfast host bridge for upstream MiniSkydive")
    parser.add_argument("--upstream", required=True, help="Path to unmodified third_party/miniskydive/src")
    parser.add_argument(
        "--voice-pack",
        default="",
        help="Optional path to Playfast offline voice data pack (site-packages + models)",
    )
    parser.add_argument(
        "--host-input-proxy",
        action="store_true",
        help="Proxy Win32 SendInput batches over the private host pipe (used under PlayfastService SYSTEM worker)",
    )
    args = parser.parse_args()

    upstream_src = Path(args.upstream).resolve()
    if str(upstream_src) not in sys.path:
        sys.path.insert(0, str(upstream_src))

    voice_pack_dir: Path | None = None
    if args.voice_pack:
        vp = Path(args.voice_pack).resolve()
        if vp.is_dir():
            voice_pack_dir = vp
            vp_site = vp / "site-packages"
            if vp_site.is_dir():
                if str(vp_site) not in sys.path:
                    sys.path.insert(0, str(vp_site))
                if sys.platform == "win32" and hasattr(os, "add_dll_directory"):
                    for dll_dir in (vp_site / "sherpa_onnx" / "lib", vp_site / "sherpa_onnx"):
                        if dll_dir.is_dir():
                            try:
                                os.add_dll_directory(str(dll_dir))
                            except OSError:
                                pass

    writer = PipeWriter(raw_out)
    bridge = HostBridge(
        upstream_src,
        writer,
        host_input_proxy=bool(args.host_input_proxy),
        voice_pack_dir=voice_pack_dir,
    )
    try:
        return asyncio.run(bridge.run(raw_in))
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
