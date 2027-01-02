"""Playfast thin host bridge & plugin host for unmodified upstream MiniSkydive.

Runs the full unmodified upstream `skydive_agent` (`create_app`, `SkydiveAppSession`,
`SkyDiveRuntime`, `WindowsExecutor`, local/remote ASR, VAD, Realtime/Gemini Live,
Computer Memory, bash tool, etc.) on the controlled Windows host over Playfast's
anonymous stdin/stdout binary pipe:

  - Core bridge (`host_bridge.py`): handles binary pipe framing, `PlayfastService`
    (`SYSTEM`) `SendInput` proxy, in-memory WebSocket/RPC transport, incremental
    screen capture, overlay coordinate remapping, and credential wiping on EOF.
  - Capabilities & AI intelligence upgrades (`plugins/`): modular, fault-isolated
    external plugins (`runtime_guards`, `roi_zoom`, `goal_supervisor`, `win_desktop`,
    and future perception/guard/dual-brain/playbook plugins) mounted in memory with
    zero modifications to `third_party/miniskydive`.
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

# Ensure sibling `os_backend/` and `plugins/` packages are importable even under Embedded Python (`._pth`).
_BRIDGE_DIR = Path(__file__).resolve().parent
if str(_BRIDGE_DIR) not in sys.path:
    sys.path.insert(0, str(_BRIDGE_DIR))

from os_backend import HostOSBackend, get_host_os_backend
from plugins import BridgePlugin, PluginManager
from plugins.action_guard import ActionGuardPlugin
from plugins.desktop_perception import DesktopPerceptionPlugin
from plugins.desktop_shortcuts import DesktopShortcutsPlugin
from plugins.dual_brain import DualBrainPlugin
from plugins.goal_supervisor import GoalSupervisorPlugin
from plugins.memory_compaction import MemoryCompactionPlugin
from plugins.playbook import PlaybookPlugin
from plugins.roi_zoom import (
    RoiZoomPlugin,
    capture_windows_roi_image,
    compute_roi_bounds,
    crop_windows_image_roi,
    get_parent_monitor_for_roi,
    register_roi_bounds,
    remap_norm_to_monitor,
    remap_point_between_frames,
    sanitize_roi_exec_frame,
)
from plugins.runtime_guards import RuntimeGuardsPlugin, enable_local_asr_prewarm, sanitize_no_proxy_env
from plugins.win_desktop import (
    WinDesktopPlugin,
    rewrite_playfast_uipi_error as _rewrite_playfast_uipi_error,
)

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

_BASE_WIRE_ACTIONS = frozenset({
    "move", "click", "double_click", "right_click", "drag", "scroll", "mouse_down", "mouse_up",
    "type", "press", "hotkey", "wait", "done", "noop",
})


def build_default_plugin_manager() -> PluginManager:
    mgr = PluginManager()
    mgr.register(RuntimeGuardsPlugin())
    mgr.register(RoiZoomPlugin())
    mgr.register(GoalSupervisorPlugin())
    mgr.register(WinDesktopPlugin())
    mgr.register(DesktopPerceptionPlugin())
    mgr.register(DesktopShortcutsPlugin())
    mgr.register(ActionGuardPlugin())
    mgr.register(MemoryCompactionPlugin())
    mgr.register(DualBrainPlugin())
    mgr.register(PlaybookPlugin())
    return mgr


DEFAULT_PLUGIN_MANAGER = build_default_plugin_manager()


def install_all_plugins(manager: PluginManager | None = None) -> PluginManager:
    """Install all registered external plugins onto upstream `skydive_agent` idempotently."""
    mgr = manager or DEFAULT_PLUGIN_MANAGER
    mgr.install_all_upstream_hooks()
    return mgr


# Backward-compatible alias for existing callers/tests.
def _install_upstream_roi_hooks() -> None:
    install_all_plugins(DEFAULT_PLUGIN_MANAGER)


def _setup_stdio(os_backend: HostOSBackend | None = None) -> tuple[Any, Any]:
    backend = os_backend or get_host_os_backend()
    return backend.configure_binary_stdio()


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

    def send(self, kind: int, payload: bytes) -> bool:
        if len(payload) > MAX_PAYLOAD:
            return False
        frame = PIPE_HEADER.pack(kind, len(payload)) + payload
        with self._lock:
            self._stream.write(frame)
            self._stream.flush()
        return True

    def send_json(self, kind: int, obj: Any) -> bool:
        data = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        return self.send(kind, data)


class HostInputProxy:
    """Routes Win32 SendInput batches to Playfast's SYSTEM host worker over the private stdin/stdout pipe."""

    updates_os_cursor: bool = True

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
            if win32_err == 19:  # ERROR_WRITE_PROTECT
                raise RuntimeError("Playfast self-protection blocked input targeting Playfast window")
            if win32_err == 5:  # ERROR_ACCESS_DENIED
                raise RuntimeError("Playfast host denied input injection (remote mouse/keyboard control disabled)")
            raise RuntimeError(f"Playfast host SendInput proxy returned 0 (win32_err={win32_err})")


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
    def __init__(self, os_backend: HostOSBackend | None = None) -> None:
        self._os_backend = os_backend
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

        backend = self._os_backend or get_host_os_backend()
        if roi_bounds is not None:
            image, mon_bounds = backend.capture_roi_image(
                display_target=display_target,
                roi_bounds=roi_bounds,
                max_edge=max_edge,
            )
            eff_quality = max(int(jpeg_quality), 82)
        else:
            image = backend.capture_screen(max_edge=max_edge, display_target=display_target)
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


def _parse_wire_action(line: str, target: Any, allowed_verbs: set[str]):
    from skydive_agent.actions.parser import parse_action_line

    if line.startswith("{") or (target is not None and not isinstance(target, dict)):
        return None
    try:
        parsed = parse_action_line(line)
    except (ValueError, OverflowError):
        return None
    if parsed is None or parsed.verb not in allowed_verbs:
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
        protect_self: bool = False,
        voice_pack_dir: Path | None = None,
        plugin_manager: PluginManager | None = None,
        os_backend: HostOSBackend | None = None,
    ) -> None:
        self.upstream_src = upstream_src
        self.writer = writer
        self.os_backend = os_backend or get_host_os_backend()
        self.protect_self = bool(protect_self)
        if self.protect_self:
            self.os_backend.protect_self = True
        self.plugins = plugin_manager or DEFAULT_PLUGIN_MANAGER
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
        self.active_roi_display_target: str = ""
        self._roi_exit_pending_at = 0.0
        self.live_on = False
        self.live_event = asyncio.Event()
        self.stop_event = asyncio.Event()
        self.playfast_display = ""
        self.user_display_target = "auto"
        self._applied_display_target: str = "auto"
        self.max_edge = 1280
        self.jpeg_quality = 58
        self.virtual_cursor = True
        self.max_steps_per_task = 160
        self.context_max_tokens = 131072
        self.click_hover_ms = 26
        self.click_hold_ms = 39
        self.remote_esc_stop = False

        self.app: Any = None
        self.rpc_client: Any = None
        self.ws: BridgeWebSocket | None = None
        self.session: Any = None
        self.executor: Any = None
        self.screen_capture = HostScreenCapture(self.os_backend)

        self.plugins.init_bridge(self)

    def _allowed_wire_verbs(self) -> set[str]:
        return set(_BASE_WIRE_ACTIONS) | self.plugins.wire_verbs()

    def _apply_playfast_config(self, pf_cfg: dict[str, Any]) -> None:
        if not isinstance(pf_cfg, dict):
            return
        self.plugins.apply_config(self, pf_cfg)

    def effective_display_target(self) -> str:
        if self.user_display_target and self.user_display_target.lower() != "auto":
            return self.user_display_target
        if self.playfast_display:
            return self.playfast_display
        return "auto"

    def effective_roi_display_target(self) -> str:
        if self.active_roi is not None and self.active_roi_display_target:
            return self.active_roi_display_target
        return self.effective_display_target()

    def _reset_roi_state(self) -> None:
        self.active_roi = None
        self.active_roi_display_target = ""
        self._roi_exit_pending_at = 0.0
        self.screen_capture.reset()

    def _sync_executor_display(self) -> None:
        target = self.effective_display_target()
        target_changed = target != self._applied_display_target
        self._applied_display_target = target
        if self.executor is not None:
            self.executor.display_target = (
                self.effective_roi_display_target()
                if (not target_changed and self.active_roi is not None)
                else target
            )
        if self.app is not None:
            rt = self.app.state.runtime
            rt.cfg.agent.display_target = target
            if self.session is not None:
                self.session.runtime.cfg.agent.display_target = target
        if target_changed:
            self._reset_roi_state()
            self.latest_frame = None
            self._recent_frames.clear()
            self.latest_monitor_bounds = None

    def bind_session_local_executor(self, session: Any) -> None:
        """Route `SkydiveAppSession._wire_executor._local_executor()` through Playfast's executor & ROI mapping."""
        wire_ex = getattr(session, "_wire_executor", None)
        if wire_ex is None or self.executor is None:
            return
        orig_local_executor = wire_ex._local_executor
        bridge = self

        class _BridgeLocalExecutorAdapter:
            async def execute(self, cmd: Any, frame: Any = None) -> Any:
                target_kind = session._resolved_target()
                if target_kind != bridge.os_backend.device_target:
                    return await orig_local_executor().execute(cmd, frame)

                exec_frame = frame
                verb = cmd.verb.lower()
                pending_overlay_xy: tuple[float, float] | None = None
                exec_display_target = (
                    bridge.effective_roi_display_target()
                    if bridge.active_roi is not None
                    else bridge.effective_display_target()
                )
                if (
                    exec_frame is not None
                    and getattr(exec_frame, "display_bounds", None) is not None
                    and getattr(exec_frame, "width", 0) > 0
                    and getattr(exec_frame, "height", 0) > 0
                ):
                    fb = (
                        int(exec_frame.display_bounds[0]),
                        int(exec_frame.display_bounds[1]),
                        int(exec_frame.display_bounds[2]),
                        int(exec_frame.display_bounds[3]),
                    )
                    if exec_display_target.lower() == "auto" and getattr(exec_frame, "display_id", ""):
                        if get_parent_monitor_for_roi(fb, display_id=str(exec_frame.display_id)) is not None:
                            exec_display_target = str(exec_frame.display_id)
                    exec_frame, precheck_err = sanitize_roi_exec_frame(
                        exec_frame, exec_display_target, bridge.os_backend
                    )
                    if precheck_err is not None:
                        from skydive_agent.types import ActionResult

                        return ActionResult(
                            command=cmd,
                            ok=False,
                            error=precheck_err,
                            elapsed_ms=0.0,
                            simulated=False,
                        )

                    if verb in ("mouse_down", "mouse_up") and "x" in cmd.args and "y" in cmd.args:
                        cspace = str(session.runtime.cfg.agent.coord_space or "pixel")
                        if cspace == "pixel":
                            local_nx = max(0.0, min(1.0, float(cmd.args["x"]) / float(exec_frame.width)))
                            local_ny = max(0.0, min(1.0, float(cmd.args["y"]) / float(exec_frame.height)))
                        else:
                            local_nx = max(0.0, min(1.0, float(cmd.args["x"]) / 1000.0))
                            local_ny = max(0.0, min(1.0, float(cmd.args["y"]) / 1000.0))
                        pending_overlay_xy = bridge._frame_norm_to_monitor(local_nx, local_ny, frame)

                ex = bridge.executor
                prev_cspace = getattr(ex, "coord_space", "pixel")
                ex.coord_space = str(session.runtime.cfg.agent.coord_space or "pixel")
                ex.display_target = exec_display_target
                try:
                    res = await ex.execute(cmd, exec_frame)
                except asyncio.CancelledError:
                    try:
                        bridge.os_backend.release_held_inputs(ex)
                    except Exception:
                        pass
                    raise
                finally:
                    ex.coord_space = prev_cspace

                if res.ok and pending_overlay_xy is not None:
                    nx, ny = pending_overlay_xy
                    if bridge.virtual_cursor:
                        bridge.writer.send_json(MSG_WS_JSON, {
                            "type": "cursor.move",
                            "data": {"nx": round(nx, 4), "ny": round(ny, 4), "verb": verb},
                        })
                    if verb == "mouse_down":
                        bridge.writer.send_json(MSG_WS_JSON, {
                            "type": "touch.ripple",
                            "data": {"nx": round(nx, 4), "ny": round(ny, 4), "verb": verb},
                        })

                bridge.plugins.notify_after_pointer_command(bridge, verb, res.ok)
                if not res.ok and bridge.os_backend.is_elevation_error(res.error):
                    rewritten = bridge.os_backend.rewrite_elevation_error(str(res.error))
                    from skydive_agent.types import ActionResult
                    res = ActionResult(
                        command=res.command,
                        ok=False,
                        error=rewritten,
                        elapsed_ms=res.elapsed_ms,
                        simulated=res.simulated,
                    )
                    bridge.writer.send_json(MSG_WS_JSON, {
                        "type": "error",
                        "data": {"code": "uipi", "message": rewritten},
                    })
                return res

        adapter = _BridgeLocalExecutorAdapter()
        wire_ex._local_executor = lambda: adapter

        rt = getattr(session, "runtime", None)
        if rt is not None and hasattr(rt, "on_event") and not getattr(session, "_pf_wait_frame_hooked", False):
            setattr(session, "_pf_wait_frame_hooked", True)

            async def _refresh_frame_after_non_live_wait(ev: Any) -> None:
                if getattr(ev, "type", "") != "action.result":
                    return
                data = getattr(ev, "data", None) or {}
                if str(data.get("verb") or "").lower() != "wait" or not data.get("ok", True):
                    return
                if bridge._should_stream_screen():
                    return
                if (
                    getattr(rt, "_cancel_event", None) is not None and rt._cancel_event.is_set()
                ) or getattr(rt, "_live_stream_frames", None):
                    return
                cap_fresh = getattr(session, "_capture_fresh_frame", None)
                if callable(cap_fresh):
                    next_seq = int(getattr(session, "latest_app_seq", 0) or 0) + 1
                    await cap_fresh(next_seq)

            rt.on_event(_refresh_frame_after_non_live_wait)

    def _frame_norm_to_monitor(self, nx: float, ny: float, f_ref: Any = None) -> tuple[float, float]:
        ref = f_ref if f_ref is not None else self.latest_frame
        fb = getattr(ref, "display_bounds", None) if ref is not None else None
        mon = self.latest_monitor_bounds
        if fb is not None and mon is None:
            b_tup = (int(fb[0]), int(fb[1]), int(fb[2]), int(fb[3]))
            mon = get_parent_monitor_for_roi(b_tup) or b_tup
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
        roi = self.active_roi
        target = self.effective_display_target()
        if roi is not None:
            image, mon_bounds = await asyncio.to_thread(
                self.os_backend.capture_roi_image,
                display_target=self.effective_roi_display_target(),
                roi_bounds=roi,
                max_edge=self.max_edge,
            )
            frame = image.encode(jpeg_quality=max(self.jpeg_quality, 82), seq=0)
            return frame, mon_bounds

        image = await asyncio.to_thread(
            self.os_backend.capture_screen,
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
                        register_roi_bounds(fb_t, eff_mon_t, display_id=str(getattr(frame, "display_id", "") or ""))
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

        if self.plugins.dispatch_server_ws(self, etype, d, msg):
            raw_text = json.dumps(msg, ensure_ascii=False, separators=(",", ":"))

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
        assert self.ws is not None
        results: list[dict[str, Any]] = []
        need_refresh = False
        allowed_verbs = self._allowed_wire_verbs()
        _POINTER_VERBS = (
            "move", "click", "double_click", "right_click", "long_press", "drag", "scroll", "mouse_down", "mouse_up"
        )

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
            parsed = _parse_wire_action(wire_norm, item.get("target"), allowed_verbs)
            ok = parsed is not None or wire_norm == 'done ""'
            err: str | None = None if ok else "unsupported_command"
            t_exec0 = time.perf_counter()

            if parsed is not None:
                handled, p_ok, p_err = await self.plugins.dispatch_wire_command(self, parsed, item)
                if handled:
                    ok, err = p_ok, p_err
                else:
                    tgt = item.get("target")
                    frame_seq = item.get("frame_seq", default_frame_seq if default_frame_seq is not None else item.get("seq"))
                    f_ref = self._lookup_frame(frame_seq) if parsed.verb in _POINTER_VERBS else self.latest_frame
                    exec_frame = f_ref
                    precheck_err: str | None = None
                    needs_coords = parsed.verb in _POINTER_VERBS and (
                        "x" in parsed.args or "x1" in parsed.args or "points" in parsed.args
                    )
                    exec_display_target = (
                        self.effective_roi_display_target()
                        if self.active_roi is not None
                        else self.effective_display_target()
                    )
                    if needs_coords:
                        if f_ref is None or getattr(f_ref, "display_bounds", None) is None or f_ref.width <= 0 or f_ref.height <= 0:
                            precheck_err = "stale_frame"
                        elif tgt is not None and not isinstance(tgt, dict):
                            precheck_err = "display_mismatch"
                        elif isinstance(tgt, dict) and "display" in tgt and str(tgt["display"]) != str(f_ref.display_id):
                            precheck_err = "display_mismatch"
                        else:
                            if exec_display_target.lower() == "auto" and getattr(f_ref, "display_id", ""):
                                fb_key = (
                                    int(f_ref.display_bounds[0]),
                                    int(f_ref.display_bounds[1]),
                                    int(f_ref.display_bounds[2]),
                                    int(f_ref.display_bounds[3]),
                                )
                                if get_parent_monitor_for_roi(fb_key, display_id=str(f_ref.display_id)) is not None:
                                    exec_display_target = str(f_ref.display_id)
                            exec_frame, precheck_err = sanitize_roi_exec_frame(
                                f_ref, exec_display_target, self.os_backend
                            )
                    if precheck_err is not None:
                        ok, err = False, precheck_err
                    else:
                        ripple_xy: tuple[float, float] | None = None
                        if (
                            tgt
                            and f_ref
                            and f_ref.width > 0
                            and f_ref.height > 0
                            and parsed.verb in ("click", "double_click", "right_click", "long_press", "drag")
                        ):
                            local_nx = max(0.0, min(1.0, float(tgt.get("x", 0)) / float(f_ref.width)))
                            local_ny = max(0.0, min(1.0, float(tgt.get("y", 0)) / float(f_ref.height)))
                            ripple_xy = self._frame_norm_to_monitor(local_nx, local_ny, f_ref)
                        self.executor.display_target = exec_display_target
                        res = await self.executor.execute(parsed, exec_frame)
                        ok, err = res.ok, res.error
                        if ok and ripple_xy is not None:
                            nx, ny = ripple_xy
                            self.writer.send_json(MSG_WS_JSON, {
                                "type": "touch.ripple",
                                "data": {"nx": round(nx, 4), "ny": round(ny, 4), "verb": parsed.verb},
                            })
                        if ok and parsed.verb == "wait":
                            await self.upload_fresh_baseline()
                        self.plugins.notify_after_pointer_command(self, parsed.verb, ok)
                    if err in ("stale_frame", "display_mismatch"):
                        need_refresh = True

                if not ok and self.os_backend.is_elevation_error(err):
                    err = self.os_backend.rewrite_elevation_error(str(err))
                    self.writer.send_json(MSG_WS_JSON, {
                        "type": "error",
                        "data": {"code": "uipi", "message": err},
                    })

            exec_ms = round((time.perf_counter() - t_exec0) * 1000.0, 1)
            results.append({"cmd_id": cid, "ok": ok, "error": err, "exec_ms": exec_ms, "at": time.time()})

        await self.ws.push_text(json.dumps({
            "type": "computer.command.results",
            "data": {"results": results},
        }))
        if need_refresh:
            asyncio.create_task(self.upload_fresh_baseline())

    def _should_stream_screen(self) -> bool:
        if self.live_on:
            return True
        if self.plugins.should_stream_screen(self):
            return True
        return False

    async def screen_loop(self) -> None:
        while not self.stop_event.is_set():
            active_stream = self._should_stream_screen()
            if not active_stream and self.latest_frame is not None:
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
                if self._should_stream_screen():
                    sample = await asyncio.to_thread(
                        self.screen_capture.capture_if_changed,
                        max_edge=self.max_edge,
                        jpeg_quality=self.jpeg_quality,
                        display_target=(
                            self.effective_roi_display_target()
                            if self.active_roi is not None
                            else self.effective_display_target()
                        ),
                        roi_bounds=self.active_roi,
                    )
                    if sample is None or not self._should_stream_screen():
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
            if path == "/v1/config" and resp.status_code == 200:
                if method == "POST":
                    pf_body = body.get("playfast") if (isinstance(body, dict) and isinstance(body.get("playfast"), dict)) else {}
                    if isinstance(body, dict) and "context_max_tokens" not in pf_body:
                        ctx_d = body.get("context")
                        if (
                            isinstance(ctx_d, dict)
                            and isinstance(ctx_d.get("max_tokens"), int)
                            and not isinstance(ctx_d.get("max_tokens"), bool)
                        ):
                            pf_body = {**pf_body, "context_max_tokens": ctx_d["max_tokens"]}
                    self._apply_playfast_config(pf_body)
                    if isinstance(resp_body, dict):
                        cap = resp_body.get("capture") or {}
                        raw_edge = cap.get("max_edge")
                        if isinstance(raw_edge, int) and not isinstance(raw_edge, bool):
                            self.max_edge = max(640, min(3840, raw_edge))
                        raw_qual = cap.get("jpeg_quality")
                        if isinstance(raw_qual, int) and not isinstance(raw_qual, bool):
                            self.jpeg_quality = max(30, min(95, raw_qual))
                        if isinstance(resp_body.get("virtual_cursor"), bool):
                            self.virtual_cursor = resp_body["virtual_cursor"]
                        if isinstance(resp_body.get("display_target"), str):
                            self.user_display_target = resp_body["display_target"].strip() or "auto"
                            self._sync_executor_display()
                if isinstance(resp_body, dict):
                    resp_body["playfast"] = self.plugins.export_config(self)
            if not self.writer.send_json(MSG_RPC_RESPONSE, {
                "id": req_id,
                "status": resp.status_code,
                "body": resp_body,
            }):
                self.writer.send_json(MSG_RPC_RESPONSE, {
                    "id": req_id,
                    "status": 502,
                    "body": {"error": "rpc_response_too_large"},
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
                enable_local_asr_prewarm(self)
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
            d = obj.get("data") or {}

            if await self.plugins.dispatch_client_ws(self, etype, d, text):
                return

            if etype in ("input.text.append", "input.audio.end"):
                self._reset_roi_state()
                await self.upload_fresh_baseline()
                self.live_event.set()
            elif etype == "live.start":
                self.live_on = True
                self.live_event.set()
            elif etype == "live.stop":
                self.live_on = False
                self.live_event.set()
            await self.ws.push_text(text)

    def _clear_secrets(self) -> None:
        self._slow_llm_api_key = ""
        if self.app is None:
            return
        rt = self.app.state.runtime
        sessions = self.app.state.sessions
        all_rts = [rt, *sessions._sessions.values(), *(s.runtime for s in sessions._app_sessions.values())]
        for r in all_rts:
            if hasattr(r.llm, "clear_secrets"):
                r.llm.clear_secrets()
            r.cfg.llm.api_key_value = ""
            r.cfg.llm.api_key_cleared = True
            r.cfg.asr.api_key_value = ""
            r.cfg.asr.api_key_cleared = True
            r.cfg.tts.api_key_value = ""
            r.cfg.tts.api_key_cleared = True

    async def run(self, raw_in: Any) -> int:
        install_all_plugins(self.plugins)
        import httpx
        from skydive_agent.api.server import create_app
        from skydive_agent.api.skydive_session import SkydiveAppSession
        from skydive_agent.config import load_config

        self.os_backend.init_process_environment()
        sanitize_no_proxy_env()

        cfg_path = self.upstream_src.parent / "config.toml"
        cfg = load_config(str(cfg_path) if cfg_path.is_file() else None)
        cfg.agent.device_target = self.os_backend.device_target
        cfg.agent.dry_run = False
        try:
            data_dir = self.os_backend.get_playfast_data_dir()
            if hasattr(cfg, "context") and hasattr(cfg.context, "runs_dir"):
                cfg.context.runs_dir = str(data_dir / "runs")
        except Exception:
            pass
        if hasattr(cfg.agent, "max_steps_per_task"):
            cfg.agent.max_steps_per_task = self.max_steps_per_task
        if hasattr(cfg, "context") and hasattr(cfg.context, "max_tokens"):
            cfg.context.max_tokens = self.context_max_tokens
        if self.voice_pack_dir is not None:
            models_dir = self.voice_pack_dir / "models"
            if models_dir.is_dir():
                cfg.asr.local_model_dir = str(models_dir)
                silero_model = models_dir / "silero_vad.onnx"
                if silero_model.is_file():
                    cfg.vad.silero_model_path = str(silero_model)
        cfg.llm.api_key_value = ""
        cfg.llm.api_key_cleared = True

        self.max_edge = max(640, min(3840, int(cfg.agent.watch_max_edge)))
        self.jpeg_quality = max(30, min(95, int(cfg.agent.jpeg_quality)))
        self.virtual_cursor = bool(cfg.agent.virtual_cursor)

        self.app = create_app(cfg)
        self.executor = self.os_backend.create_executor(
            input_proxy=self.input_proxy,
            display_target=self.effective_display_target(),
            click_hover_ms=self.click_hover_ms,
            click_hold_ms=self.click_hold_ms,
        )
        self._applied_display_target = self.effective_display_target()
        self.ws = BridgeWebSocket(self._on_server_text)
        self.session = SkydiveAppSession(self.ws, self.app.state.runtime)
        self.plugins.notify_session_ready(self, self.session)
        self.bind_session_local_executor(self.session)
        self.app.state.sessions.register_app_session(self.session)

        transport = httpx.ASGITransport(app=self.app)
        self.rpc_client = httpx.AsyncClient(transport=transport, base_url="http://127.0.0.1", timeout=60.0)

        disps = self.os_backend.list_displays()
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
            self.plugins.stop_bridge(self)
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
        sys.stderr.flush()
        os._exit(0)


def main() -> int:
    os_backend = get_host_os_backend()
    raw_in, raw_out = _setup_stdio(os_backend)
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
        help="Proxy OS input batches over the private host pipe (used under PlayfastService SYSTEM worker)",
    )
    parser.add_argument(
        "--protect-self",
        action="store_true",
        help="Enforce OS-level self-protection so local desktop MiniSkydive can never touch Playfast windows",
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
                os_backend.register_dll_directories([vp_site / "sherpa_onnx" / "lib", vp_site / "sherpa_onnx"])

    writer = PipeWriter(raw_out)
    bridge = HostBridge(
        upstream_src,
        writer,
        host_input_proxy=bool(args.host_input_proxy),
        protect_self=bool(args.protect_self),
        voice_pack_dir=voice_pack_dir,
        os_backend=os_backend,
    )
    try:
        return asyncio.run(bridge.run(raw_in))
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
