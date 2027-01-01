"""Plugin: Tactile action feedback, 3-strike no-effect guard, & 3-gate adaptive settle (`ActionGuardPlugin`).

Strictly OS-agnostic (`docs/miniskydive-upstream-sync.md` §一.2): all OS cursor/focus/window
queries route through `HostOSBackend` (`os_backend/`).

Capabilities:
  1. **Dual-Signal Action Verification (Pixel Diff + OS Focus/Window Diff)**:
     Computes sub-millisecond masked thumbnail & target-neighborhood pixel diffs plus changed
     bounding-box regions, combined with `DesktopStateSnapshot.state_signature()` so subtle
     non-pixel transitions (e.g. focusing an empty text input caret) are never misjudged as failed.
  2. **3-Strike No-Effect Interruption (default `no_effect_max_streak = 3`)**:
     Allows 1-2 exploratory clicks (e.g. click-to-focus then click-to-act), while immediately
     breaking blind fast-action loops on the 3rd consecutive zero-effect mutating GUI step and
     handing off to the Slow Reflector with a concrete recovery diagnostic.
     Stateful `mouse_down` -> `move` hold sequences (`has_held_inputs() == True`) are never
     interrupted or counted as failed strikes.
  3. **3-Gate Adaptive Post-Action Settle (In-Memory Frame-to-Frame Stability)**:
     Replaces blind fixed `250ms` sleeps without writing intermediate probe frames to `frames/`:
       - Gate 1 (Dynamic scene / held-button / pure-zoom fast bypass): never stalls on game/video
         backgrounds, mid-drag held buttons, or synthetic ROI crop switches.
       - Gate 2 (Fast UI probe ~100ms + frame-to-frame settle confirmation): localized minor UI
         responses (<1.5% global diff) release immediately at ~100ms; larger modal/menu/page
         transitions verify frame-to-frame stability (<0.8% inter-frame diff across short in-memory
         probes, capped at ~350ms) so half-rendered animations are never captured early.
       - Gate 3 (Selective low-frequency extension): extends in-memory probing when OS cursor
         reports busy/loading or after app/URL/window-launch actions, then confirms stabilization.
"""
from __future__ import annotations

import asyncio
import contextvars
from dataclasses import dataclass, field
import inspect
import io
import re
import time
import weakref
from typing import Any

from os_backend import DesktopStateSnapshot, HostOSBackend, get_host_os_backend

from . import BridgePlugin, PluginManager, get_enrich_memory_context

_STRIKE_MUTATING_VERBS = frozenset({
    "click",
    "double_click",
    "right_click",
    "long_press",
    "drag",
    "mouse_up",
    "scroll",
    "type",
    "paste",
    "press",
    "hotkey",
    "focus_window",
    "stroke",
    "circle",
    "ellipse",
})

_HEAVY_LAUNCH_VERBS = frozenset({
    "open_app",
    "open_url",
    "focus_window",
    "double_click",
})

_OVERLAY_ONLY_VERBS = frozenset({
    "pen",
    "marker",
    "label",
    "caption",
    "clear",
})

_PURE_VIEW_VERBS = frozenset({
    "zoom",
    "zoom_out",
})

# Localized minor UI change threshold (<1.5% of screen: caret, button highlight, checkbox).
_SETTLE_MINOR_GLOBAL_RATIO = 0.015
# Inter-frame stability threshold (<0.8% global diff between two consecutive probes = animation settled).
_SETTLE_F2F_STABLE_RATIO = 0.008


@dataclass
class FrameDiffReport:
    """Sub-millisecond visual diff metrics between pre-action and post-action frames."""

    valid: bool = False
    global_ratio: float = 0.0
    local_ratio: float = 0.0
    changed_bbox: tuple[int, int, int, int] | None = None  # (x1, y1, x2, y2) in post_frame coords

    def region_label(self) -> str:
        if self.changed_bbox is None:
            return "none"
        x1, y1, x2, y2 = self.changed_bbox
        return f"X={x1}..{x2}, Y={y1}..{y2}"


def _extract_command_points(
    cmds: list[Any],
    frame_w: int,
    frame_h: int,
    *,
    coord_space: str = "pixel",
) -> list[tuple[float, float]]:
    """Extract normalized `[0..1]` impact coordinates from any mouse/drag command variant."""
    pts: list[tuple[float, float]] = []
    fw = max(1.0, float(frame_w))
    fh = max(1.0, float(frame_h))

    def _add(rx: Any, ry: Any) -> None:
        try:
            fx, fy = float(rx), float(ry)
        except (TypeError, ValueError):
            return
        if coord_space == "pixel":
            nx = max(0.0, min(1.0, fx / fw))
            ny = max(0.0, min(1.0, fy / fh))
        else:
            nx = max(0.0, min(1.0, fx / 1000.0))
            ny = max(0.0, min(1.0, fy / 1000.0))
        pts.append((nx, ny))

    for cmd in cmds:
        args = getattr(cmd, "args", None)
        if not isinstance(args, dict):
            continue
        if "x" in args and "y" in args:
            _add(args["x"], args["y"])
        if "cx" in args and "cy" in args:
            _add(args["cx"], args["cy"])
        raw_points = args.get("points")
        if isinstance(raw_points, list) and raw_points:
            for p in (raw_points[0], raw_points[-1]):
                if isinstance(p, (list, tuple)) and len(p) >= 2:
                    _add(p[0], p[1])
        elif all(k in args for k in ("x1", "y1", "x2", "y2")):
            _add(args["x1"], args["y1"])
            _add(args["x2"], args["y2"])
    return pts


@dataclass
class _InMemoryProbeFrame:
    """Lightweight pre-downscaled grayscale probe frame avoiding intermediate JPEG encode/decode."""

    gray_grid: Any
    width: int
    height: int
    display_bounds: tuple[int, int, int, int] | None = None
    ts: float = 0.0
    jpeg_bytes: bytes = b""


def _build_probe_frame_from_raw(raw_image: Any) -> _InMemoryProbeFrame | None:
    rgb = getattr(raw_image, "rgb", None)
    if rgb is None:
        return None
    try:
        import numpy as np
        from PIL import Image

        grid = np.asarray(rgb.convert("L").resize((96, 54), Image.Resampling.BILINEAR), dtype=np.int16)
        raw_bounds = getattr(raw_image, "display_bounds", None)
        dbounds = (
            (int(raw_bounds[0]), int(raw_bounds[1]), int(raw_bounds[2]), int(raw_bounds[3]))
            if (raw_bounds is not None and len(raw_bounds) == 4)
            else None
        )
        return _InMemoryProbeFrame(
            gray_grid=grid,
            width=max(1, int(rgb.width)),
            height=max(1, int(rgb.height)),
            display_bounds=dbounds,
            ts=time.time(),
        )
    except Exception:
        return None


def _extract_gray_grid(frame: Any) -> tuple[Any, int, int] | None:
    grid = getattr(frame, "gray_grid", None)
    if grid is not None:
        return (
            grid,
            max(1, int(getattr(frame, "width", 1) or 1)),
            max(1, int(getattr(frame, "height", 1) or 1)),
        )
    rgb = getattr(frame, "rgb", None)
    if rgb is not None:
        try:
            import numpy as np
            from PIL import Image

            g = np.asarray(rgb.convert("L").resize((96, 54), Image.Resampling.BILINEAR), dtype=np.int16)
            return g, max(1, int(rgb.width)), max(1, int(rgb.height))
        except Exception:
            return None
    raw_bytes = getattr(frame, "jpeg_bytes", b"") or b""
    if len(raw_bytes) < 64:
        return None
    try:
        import numpy as np
        from PIL import Image

        with Image.open(io.BytesIO(raw_bytes)) as im:
            pw_real, ph_real = im.size
            g = np.asarray(im.convert("L").resize((96, 54), Image.Resampling.BILINEAR), dtype=np.int16)
        return g, max(1, int(pw_real)), max(1, int(ph_real))
    except Exception:
        return None


def compute_frame_diff_report(
    pre_frame: Any,
    post_frame: Any,
    *,
    impact_points_norm: list[tuple[float, float]] | None = None,
) -> FrameDiffReport:
    """Compare two `ScreenFrame` / `_InMemoryProbeFrame` objects in `< 0.5 ms` using masked `96x54` grayscale grids."""
    if pre_frame is None or post_frame is None:
        return FrameDiffReport(valid=False)

    pre_bytes = getattr(pre_frame, "jpeg_bytes", b"") or b""
    post_bytes = getattr(post_frame, "jpeg_bytes", b"") or b""
    pre_has_src = (
        getattr(pre_frame, "gray_grid", None) is not None
        or getattr(pre_frame, "rgb", None) is not None
        or len(pre_bytes) >= 64
    )
    post_has_src = (
        getattr(post_frame, "gray_grid", None) is not None
        or getattr(post_frame, "rgb", None) is not None
        or len(post_bytes) >= 64
    )
    if not pre_has_src or not post_has_src:
        return FrameDiffReport(valid=False)

    # Resolution or ROI display_bounds transition (e.g. zoom / zoom_out / monitor switch) is a definite change.
    if getattr(pre_frame, "display_bounds", None) != getattr(post_frame, "display_bounds", None):
        pw = max(1, int(getattr(post_frame, "width", 1)))
        ph = max(1, int(getattr(post_frame, "height", 1)))
        return FrameDiffReport(valid=True, global_ratio=1.0, local_ratio=1.0, changed_bbox=(0, 0, pw, ph))

    if len(pre_bytes) >= 64 and len(post_bytes) >= 64 and pre_bytes == post_bytes:
        return FrameDiffReport(valid=True, global_ratio=0.0, local_ratio=0.0, changed_bbox=None)

    ext0 = _extract_gray_grid(pre_frame)
    ext1 = _extract_gray_grid(post_frame)
    if ext0 is None or ext1 is None:
        return FrameDiffReport(valid=False)

    import numpy as np

    gw, gh = 96, 54
    g0, _, _ = ext0
    g1, pw_real, ph_real = ext1

    delta = np.abs(g1 - g0)
    mask = np.ones((gh, gw), dtype=bool)
    # Mask bottom-right system tray clock corner so minute rollovers never fake a UI response.
    mask[int(gh * 0.90) :, int(gw * 0.82) :] = False

    changed = (delta >= 12) & mask
    denom = max(1, int(np.sum(mask)))
    global_ratio = float(np.sum(changed)) / float(denom)

    local_ratio = 0.0
    if impact_points_norm:
        for nx, ny in impact_points_norm:
            cx = int(round(nx * (gw - 1)))
            cy = int(round(ny * (gh - 1)))
            x0, x1 = max(0, cx - 7), min(gw, cx + 8)
            y0, y1 = max(0, cy - 5), min(gh, cy + 6)
            patch = delta[y0:y1, x0:x1]
            if patch.size > 0:
                p_changed = float(np.sum(patch >= 10)) / float(patch.size)
                if p_changed > local_ratio:
                    local_ratio = p_changed

    bbox: tuple[int, int, int, int] | None = None
    ys, xs = np.nonzero(changed)
    if xs.size > 0 and ys.size > 0:
        fw = max(1, int(getattr(post_frame, "width", pw_real) or pw_real))
        fh = max(1, int(getattr(post_frame, "height", ph_real) or ph_real))
        bx1 = int(round((int(xs.min()) / float(gw)) * fw))
        by1 = int(round((int(ys.min()) / float(gh)) * fh))
        bx2 = min(fw, int(round(((int(xs.max()) + 1) / float(gw)) * fw)))
        by2 = min(fh, int(round(((int(ys.max()) + 1) / float(gh)) * fh)))
        bbox = (bx1, by1, bx2, by2)

    return FrameDiffReport(
        valid=True,
        global_ratio=global_ratio,
        local_ratio=local_ratio,
        changed_bbox=bbox,
    )


def _is_strike_eligible_step(cmds: list[Any], *, held_inputs_active: bool) -> bool:
    """Return True if this step should increment the no-effect counter when nothing changed."""
    if not cmds or held_inputs_active:
        return False
    has_eligible = False
    for c in cmds:
        v = str(getattr(c, "verb", "") or "").lower()
        args = getattr(c, "args", None) or {}
        if v in _OVERLAY_ONLY_VERBS:
            continue
        if v in ("circle", "ellipse") and "color" in args:
            continue
        if v in ("mouse_down", "move", "wait", "zoom", "zoom_out", "say", "noop", "done", "escalate"):
            continue
        if v in _STRIKE_MUTATING_VERBS:
            has_eligible = True
    return has_eligible


@dataclass
class _RuntimeGuardState:
    max_no_effect_streak: int = 3
    adaptive_settle_enabled: bool = True
    orig_settle_ms: int | None = None
    orig_burst_cap: int | None = None
    burst_override_active: bool = False

    step_baseline_taken: bool = False
    pre_frame: Any = None
    pre_os_snap: DesktopStateSnapshot = field(default_factory=DesktopStateSnapshot)
    was_dynamic_scene: bool = False
    pending_cmds: list[Any] = field(default_factory=list)
    pending_all_ok: bool = True

    no_effect_streak: int = 0
    local_dead_click_streak: int = 0
    no_effect_cmds: list[str] = field(default_factory=list)
    last_step_had_effect: bool = False
    last_step_os_changed: bool = False
    last_step_local_ratio: float = 0.0
    last_step_global_ratio: float = 0.0
    last_step_was_dynamic: bool = False
    task_stumbled: bool = False
    forced_reflect_reason: str = ""
    forced_reflect_notes: list[str] = field(default_factory=list)
    pending_fast_feedback: str = ""
    last_reflect_diff_note: str = ""


def _extract_1step_loop_sig(loop_note: str) -> str:
    for pat in (
        r"entered a 1-step repeating loop \((.+)\)\.\s*Abandon\b",
        r"entered a 1-step repeating loop \((.+)\)\.",
        r"entered a 1-step repeating loop \(([^)]+)\)",
    ):
        m = re.search(pat, loop_note, re.DOTALL)
        if m and m.group(1).strip():
            return m.group(1).strip()
    return "repeated action"


_RUNTIME_STATES: "weakref.WeakKeyDictionary[Any, _RuntimeGuardState]" = weakref.WeakKeyDictionary()
_REFLECTOR_TO_RUNTIME: "weakref.WeakKeyDictionary[Any, Any]" = weakref.WeakKeyDictionary()
_ACTIVE_RUNTIME_VAR: contextvars.ContextVar[Any] = contextvars.ContextVar("pf_action_guard_rt", default=None)


def get_runtime_guard_state(rt: Any, *, max_streak: int = 3, adaptive_settle: bool = True) -> _RuntimeGuardState:
    st = _RUNTIME_STATES.get(rt)
    if st is None:
        st = _RuntimeGuardState(
            max_no_effect_streak=max(2, int(max_streak)),
            adaptive_settle_enabled=bool(adaptive_settle),
        )
        _RUNTIME_STATES[rt] = st
    if getattr(rt, "reflector", None) is not None:
        _REFLECTOR_TO_RUNTIME[rt.reflector] = rt
    return st


class ActionGuardPlugin(BridgePlugin):
    """3-strike no-effect loop breaker, changed-region annotator, and 3-gate adaptive settle."""

    name = "action_guard"

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.agent.reflector as reflector_mod
        import skydive_agent.agent.runtime as runtime_mod
        import skydive_agent.api.skydive_session as session_mod

        def _active_backend() -> HostOSBackend:
            b = manager.active_bridge
            if b is not None and getattr(b, "os_backend", None) is not None:
                return b.os_backend
            return get_host_os_backend()

        def _active_executor(rt: Any) -> Any:
            b = manager.active_bridge
            if b is not None and getattr(b, "executor", None) is not None:
                return b.executor
            return getattr(rt, "executor", None)

        def _record_pre_action_command(rt: Any, cmd: Any, frame: Any) -> None:
            st = get_runtime_guard_state(rt)
            if not st.step_baseline_taken:
                st.step_baseline_taken = True
                st.pre_frame = frame if frame is not None else getattr(rt, "_latest_frame", None)
                st.pre_os_snap = _active_backend().query_desktop_state()
                st.was_dynamic_scene = bool(getattr(rt, "_live_stream_frames", None))
                st.pending_cmds.clear()
                st.pending_all_ok = True
            st.pending_cmds.append(cmd)

        def _record_post_action_result(rt: Any, res: Any) -> None:
            st = _RUNTIME_STATES.get(rt)
            if st is not None and res is not None and not getattr(res, "ok", True):
                st.pending_all_ok = False

        # 1. Hook `_SkydiveWireExecutor.execute` to snapshot pre-action frame & OS focus state.
        orig_wire_execute = session_mod._SkydiveWireExecutor.execute

        async def _patched_wire_execute(self_exec: Any, cmd: Any, frame: Any) -> Any:
            rt = getattr(getattr(self_exec, "_session", None), "runtime", None)
            if rt is not None:
                use_fr = getattr(self_exec._session, "latest_app_frame", None) or frame
                _record_pre_action_command(rt, cmd, use_fr)
            res = await orig_wire_execute(self_exec, cmd, frame)
            if rt is not None:
                _record_post_action_result(rt, res)
            return res

        session_mod._SkydiveWireExecutor.execute = _patched_wire_execute

        # 2. Hook `SkyDiveRuntime._run_goal` to manage per-task state, wrap direct executors, & restore settings.
        orig_run_goal = runtime_mod.SkyDiveRuntime._run_goal

        async def _patched_run_goal(self_rt: Any, goal: str, *args: Any, **kwargs: Any) -> dict[str, Any]:
            if kwargs.get("early_partial") or kwargs.get("proactive_watch"):
                return await orig_run_goal(self_rt, goal, *args, **kwargs)

            b = manager.active_bridge
            max_streak = int(getattr(b, "no_effect_max_streak", 3)) if b is not None else 3
            adaptive_on = bool(getattr(b, "adaptive_settle_enabled", True)) if b is not None else True

            st = get_runtime_guard_state(self_rt, max_streak=max_streak, adaptive_settle=adaptive_on)
            st.max_no_effect_streak = max(2, max_streak)
            st.adaptive_settle_enabled = adaptive_on
            st.no_effect_streak = 0
            st.local_dead_click_streak = 0
            st.no_effect_cmds.clear()
            st.last_step_had_effect = False
            st.last_step_os_changed = False
            st.last_step_local_ratio = 0.0
            st.last_step_global_ratio = 0.0
            st.last_step_was_dynamic = False
            st.task_stumbled = False
            st.forced_reflect_reason = ""
            st.forced_reflect_notes.clear()
            st.pending_fast_feedback = ""
            st.last_reflect_diff_note = ""
            st.step_baseline_taken = False
            st.pending_cmds.clear()

            prev_settle_ms = int(self_rt.cfg.agent.post_action_settle_ms)
            prev_burst_cap = int(self_rt.cfg.agent.fast_burst_max_steps)
            st.orig_settle_ms = prev_settle_ms
            st.orig_burst_cap = prev_burst_cap

            if adaptive_on and not self_rt.cfg.agent.dry_run:
                self_rt.cfg.agent.post_action_settle_ms = 0

            # Also wrap standalone `self_rt.executor` when not running through `_SkydiveWireExecutor`.
            raw_ex = getattr(self_rt, "executor", None)
            wrapped_direct = False
            orig_ex_execute = None
            if raw_ex is not None and type(raw_ex).__name__ != "_SkydiveWireExecutor":
                orig_ex_execute = raw_ex.execute
                wrapped_direct = True

                async def _direct_exec_wrapper(cmd: Any, frame: Any = None) -> Any:
                    _record_pre_action_command(self_rt, cmd, frame)
                    res = await orig_ex_execute(cmd, frame)
                    _record_post_action_result(self_rt, res)
                    return res

                raw_ex.execute = _direct_exec_wrapper

            rt_token = _ACTIVE_RUNTIME_VAR.set(self_rt)
            try:
                return await orig_run_goal(self_rt, goal, *args, **kwargs)
            finally:
                _ACTIVE_RUNTIME_VAR.reset(rt_token)
                if wrapped_direct and raw_ex is not None and orig_ex_execute is not None:
                    raw_ex.execute = orig_ex_execute
                self_rt.cfg.agent.post_action_settle_ms = prev_settle_ms
                self_rt.cfg.agent.fast_burst_max_steps = prev_burst_cap
                st.burst_override_active = False
                st.step_baseline_taken = False
                st.pending_cmds.clear()

        runtime_mod.SkyDiveRuntime._run_goal = _patched_run_goal

        # 3. Hook `SkyDiveRuntime._capture_post_action_frame` for 3-Gate Adaptive Settle & 3-Strike Evaluation.
        orig_capture_post = runtime_mod.SkyDiveRuntime._capture_post_action_frame

        async def _probe_frame_in_memory(self_rt: Any) -> Any:
            """Capture a live probe frame strictly in memory without writing to `frames/` or advancing `seq`."""
            b = manager.active_bridge
            if (
                b is not None
                and getattr(b, "session", None) is not None
                and getattr(b.session, "runtime", None) is self_rt
            ):
                os_b = getattr(b, "os_backend", None)
                if os_b is not None:
                    try:
                        roi = getattr(b, "active_roi", None)
                        target = (
                            b.effective_display_target()
                            if callable(getattr(b, "effective_display_target", None))
                            else "auto"
                        )
                        max_edge = int(getattr(b, "max_edge", 1280) or 1280)
                        if roi is not None:
                            raw_img, _ = await asyncio.to_thread(
                                os_b.capture_roi_image,
                                display_target=target,
                                roi_bounds=roi,
                                max_edge=max_edge,
                            )
                        else:
                            raw_img = await asyncio.to_thread(
                                os_b.capture_screen,
                                max_edge=max_edge,
                                display_target=target,
                            )
                        probe = _build_probe_frame_from_raw(raw_img)
                        if probe is not None:
                            return probe
                    except Exception:
                        pass
                if callable(getattr(b, "_capture_current_frame", None)):
                    try:
                        fr, _ = await b._capture_current_frame()
                        return fr
                    except Exception:
                        pass

            fresh_prov = getattr(self_rt, "_fresh_frame_provider", None)
            if fresh_prov is not None:
                try:
                    cand = fresh_prov(int(getattr(self_rt, "_frame_seq", 0)) + 1)
                    if inspect.isawaitable(cand):
                        cand = await cand
                    if cand is not None:
                        return cand
                except Exception:
                    pass

            frame_prov = getattr(self_rt, "_frame_provider", None)
            if frame_prov is not None:
                try:
                    return await asyncio.to_thread(frame_prov, int(getattr(self_rt, "_frame_seq", 0)) + 1)
                except Exception:
                    pass

            if getattr(getattr(self_rt, "cfg", None), "agent", None) is not None and self_rt.cfg.agent.auto_capture_screen:
                try:
                    probe_backend = _active_backend()
                    img = await asyncio.to_thread(
                        probe_backend.capture_screen,
                        max_edge=int(self_rt.cfg.agent.watch_max_edge),
                        display_target=str(self_rt.cfg.agent.display_target or "auto"),
                    )
                    probe = _build_probe_frame_from_raw(img)
                    if probe is not None:
                        return probe
                    return img.encode(jpeg_quality=int(self_rt.cfg.agent.jpeg_quality), seq=0)
                except Exception:
                    pass
            return None

        async def _patched_capture_post_action_frame(
            self_rt: Any,
            label: str,
            *,
            fresh_after: float,
        ) -> tuple[Any, bool]:
            st = _RUNTIME_STATES.get(self_rt)
            is_step_capture = label.startswith("after_step_") or label == "after_early_action"
            if st is None or not is_step_capture:
                return await orig_capture_post(self_rt, label, fresh_after=fresh_after)

            backend = _active_backend()
            executor = _active_executor(self_rt)
            held_now = backend.has_held_inputs(executor)
            cmds = list(st.pending_cmds)
            all_ok = st.pending_all_ok
            pre_fr = st.pre_frame if st.pre_frame is not None else getattr(self_rt, "_latest_frame", None)
            pre_snap = st.pre_os_snap
            was_dynamic = st.was_dynamic_scene

            # Reset step baseline immediately so the next step starts clean.
            st.step_baseline_taken = False
            st.pending_cmds.clear()
            st.pending_all_ok = True

            cspace = str(self_rt.cfg.agent.coord_space or "pixel")
            ref_w = int(getattr(pre_fr, "width", 1280) or 1280)
            ref_h = int(getattr(pre_fr, "height", 720) or 720)
            impact_pts = _extract_command_points(cmds, ref_w, ref_h, coord_space=cspace)

            def _eval_change(cand_fr: Any) -> tuple[FrameDiffReport, DesktopStateSnapshot, bool]:
                post_snap = backend.query_desktop_state()
                diff_rep = compute_frame_diff_report(pre_fr, cand_fr, impact_points_norm=impact_pts)
                os_changed = post_snap.state_signature() != pre_snap.state_signature()
                visual_changed = diff_rep.valid and (
                    diff_rep.global_ratio >= 0.0035 or diff_rep.local_ratio >= 0.018
                )
                return diff_rep, post_snap, (visual_changed or os_changed)

            async def _settle_inter_frame(
                seed_probe: Any,
                wait_schedule: tuple[float, ...],
            ) -> tuple[Any, FrameDiffReport, DesktopStateSnapshot, bool]:
                """Poll in-memory probes until two consecutive frames stabilize (<0.8% diff) and cursor isn't busy."""
                cur_probe = seed_probe
                cur_diff, cur_snap, cur_eff = _eval_change(cur_probe)
                for w_s in wait_schedule:
                    await asyncio.sleep(w_s)
                    nxt_probe = await _probe_frame_in_memory(self_rt)
                    if nxt_probe is None:
                        break
                    f2f = compute_frame_diff_report(cur_probe, nxt_probe)
                    cur_probe = nxt_probe
                    cur_diff, cur_snap, cur_eff = _eval_change(cur_probe)
                    cur_busy = (cur_snap.cursor_busy is True) or (backend.is_cursor_busy() is True)
                    if not cur_busy and f2f.valid and f2f.global_ratio < _SETTLE_F2F_STABLE_RATIO:
                        break
                return cur_probe, cur_diff, cur_snap, cur_eff

            # Execute 3-Gate Adaptive Settle when enabled (and when pre_fr has real image bytes).
            pre_has_real_img = pre_fr is not None and len(getattr(pre_fr, "jpeg_bytes", b"") or b"") >= 64
            already_waited_long = any(
                float((getattr(c, "args", None) or {}).get("ms", 0) or 0) >= 180.0 for c in cmds
            )
            is_pure_view = bool(cmds) and all(str(getattr(c, "verb", "")).lower() in _PURE_VIEW_VERBS for c in cmds)

            if not st.adaptive_settle_enabled or self_rt.cfg.agent.dry_run or not pre_has_real_img:
                post_fr, is_fresh = await orig_capture_post(self_rt, label, fresh_after=fresh_after)
                diff_rep, post_snap, had_effect = _eval_change(post_fr)
            elif held_now or is_pure_view:
                # Gate 1A: Stateful `mouse_down` drag hold or synthetic ROI zoom -> minimal flush, zero stall.
                await asyncio.sleep(0.015 if is_pure_view else 0.035)
                post_fr, is_fresh = await orig_capture_post(self_rt, label, fresh_after=fresh_after)
                diff_rep, post_snap, had_effect = _eval_change(post_fr)
            elif was_dynamic or already_waited_long:
                # Gate 1B: Moving game/video background or timed hold already elapsed -> crisp 95ms settle.
                await asyncio.sleep(0.095)
                post_fr, is_fresh = await orig_capture_post(self_rt, label, fresh_after=fresh_after)
                diff_rep, post_snap, had_effect = _eval_change(post_fr)
            else:
                # Gate 2: Fast ~100ms in-memory UI probe (zero intermediate disk writes to `frames/`).
                await asyncio.sleep(0.100)
                last_probe = await _probe_frame_in_memory(self_rt)
                if last_probe is None:
                    post_fr, is_fresh = await orig_capture_post(self_rt, label, fresh_after=fresh_after)
                    diff_rep, post_snap, had_effect = _eval_change(post_fr)
                else:
                    diff_rep, post_snap, had_effect = _eval_change(last_probe)
                    busy_now = (post_snap.cursor_busy is True) or (backend.is_cursor_busy() is True)
                    is_heavy = any(str(getattr(c, "verb", "")).lower() in _HEAVY_LAUNCH_VERBS for c in cmds)

                    if had_effect and not busy_now and not is_heavy:
                        # Minor localized UI state change (<1.5% global diff) releases immediately at ~100ms;
                        # larger modal/menu/page transitions verify inter-frame stability (up to ~350ms cap).
                        if diff_rep.global_ratio >= _SETTLE_MINOR_GLOBAL_RATIO:
                            last_probe, diff_rep, post_snap, had_effect = await _settle_inter_frame(
                                last_probe, (0.075, 0.085, 0.090)
                            )
                    elif busy_now or is_heavy:
                        # Gate 3A: Busy cursor or app/URL/window launch -> low-frequency in-memory extension + settle.
                        for extra_wait in (0.180, 0.240, 0.300):
                            await asyncio.sleep(extra_wait)
                            nxt_probe = await _probe_frame_in_memory(self_rt)
                            if nxt_probe is None:
                                break
                            f2f = compute_frame_diff_report(last_probe, nxt_probe)
                            last_probe = nxt_probe
                            diff_rep, post_snap, had_effect = _eval_change(last_probe)
                            busy_now = (post_snap.cursor_busy is True) or (backend.is_cursor_busy() is True)
                            if had_effect and not busy_now:
                                if not (f2f.valid and f2f.global_ratio < _SETTLE_F2F_STABLE_RATIO):
                                    last_probe, diff_rep, post_snap, had_effect = await _settle_inter_frame(
                                        last_probe, (0.075, 0.085)
                                    )
                                break
                    else:
                        # Gate 3B: No effect yet at 100ms -> single +110ms confirmation (~210ms total) for normal menus.
                        await asyncio.sleep(0.110)
                        nxt_probe = await _probe_frame_in_memory(self_rt)
                        if nxt_probe is not None:
                            last_probe = nxt_probe
                            diff_rep, post_snap, had_effect = _eval_change(last_probe)
                            busy_now = (post_snap.cursor_busy is True) or (backend.is_cursor_busy() is True)
                            if (had_effect and diff_rep.global_ratio >= _SETTLE_MINOR_GLOBAL_RATIO) or busy_now:
                                last_probe, diff_rep, post_snap, had_effect = await _settle_inter_frame(
                                    last_probe, (0.075, 0.085)
                                )

                    # Persist ONLY the final settled frame once to `history/frames/` and UI stream.
                    now_ts = time.time()
                    probe_ts = float(getattr(last_probe, "ts", 0.0) or 0.0) if last_probe is not None else 0.0
                    if probe_ts > fresh_after:
                        eff_fresh_after = max(fresh_after, min(probe_ts - 1e-6, now_ts - 0.005))
                    else:
                        eff_fresh_after = fresh_after
                    post_fr, is_fresh = await orig_capture_post(self_rt, label, fresh_after=eff_fresh_after)
                    if post_fr is not None:
                        diff_rep, post_snap, had_effect = _eval_change(post_fr)

            # Update 3-Strike No-Effect state & Changed-Region feedback (only on full fast steps, not partial speech).
            # Normal effective steps inject ZERO tokens into the Fast model's permanent memory (`pending_fast_feedback = ""`),
            # reserving changed-region summaries strictly for the Slow Reflector's quality verification.
            if label.startswith("after_step_"):
                eligible = _is_strike_eligible_step(cmds, held_inputs_active=held_now)
                os_changed = post_snap.state_signature() != pre_snap.state_signature()
                st.last_step_os_changed = os_changed
                st.last_step_local_ratio = float(diff_rep.local_ratio) if diff_rep.valid else 0.0
                st.last_step_global_ratio = float(diff_rep.global_ratio) if diff_rep.valid else 0.0
                st.last_step_was_dynamic = bool(was_dynamic)

                if had_effect:
                    is_pure_point_click = (
                        eligible
                        and all_ok
                        and bool(cmds)
                        and all(str(getattr(c, "verb", "") or "").lower() in ("click", "right_click", "double_click", "long_press") for c in cmds)
                        and bool(impact_pts)
                    )
                    distant_only_diff = (
                        is_pure_point_click
                        and not os_changed
                        and diff_rep.valid
                        and diff_rep.local_ratio < 0.018
                    )
                    if distant_only_diff:
                        st.last_step_had_effect = False
                        st.no_effect_streak = 0
                        st.local_dead_click_streak += 1
                        cmd_desc = " + ".join(str(getattr(c, "raw", getattr(c, "verb", ""))) for c in cmds)[:80]
                        st.no_effect_cmds.append(cmd_desc)
                        pct = round(diff_rep.global_ratio * 100.0, 1)
                        reg = diff_rep.region_label()
                        st.last_reflect_diff_note = (
                            f"[Screen Diff] Global screen changed ~{pct}% (active region: {reg}), "
                            "but ~0.0% changed near clicked target (background animation/video likely; "
                            "target itself did not respond)."
                        )
                        if st.local_dead_click_streak >= st.max_no_effect_streak:
                            st.task_stumbled = True
                            backend.release_held_inputs(executor)
                            recent_seq = " -> ".join(st.no_effect_cmds[-st.max_no_effect_streak :])
                            st.forced_reflect_notes.append(f"3-strike local dead-click: {recent_seq}")
                            if len(st.forced_reflect_notes) > 4:
                                del st.forced_reflect_notes[:-4]
                            st.forced_reflect_reason = (
                                f"[3-Strike No-Effect Guard] Fast executor executed {st.local_dead_click_streak} "
                                f"consecutive clicks with ~0% change near the target and 0 OS focus/window change "
                                f"({recent_seq}), despite distant background animation. Stop clicking the same spot: "
                                "check target coordinates, `double_click`, `focus_window`, modal blockers, or `zoom`."
                            )
                            st.pending_fast_feedback = ""
                            st.local_dead_click_streak = 0
                            st.no_effect_cmds.clear()
                            if st.orig_burst_cap is None:
                                st.orig_burst_cap = int(self_rt.cfg.agent.fast_burst_max_steps)
                            self_rt.cfg.agent.fast_burst_max_steps = 1
                            st.burst_override_active = True
                        else:
                            st.pending_fast_feedback = (
                                f"[Action Feedback] Last click (`{cmd_desc}`) produced ~0% local change near target "
                                f"and 0 OS focus change (local dead-click streak: {st.local_dead_click_streak}/{st.max_no_effect_streak}; "
                                "distant screen diff may be video/animation). Verify target coordinates or try `double_click` / `zoom`."
                            )
                    else:
                        st.last_step_had_effect = True
                        st.no_effect_streak = 0
                        st.local_dead_click_streak = 0
                        st.no_effect_cmds.clear()
                        st.pending_fast_feedback = ""
                        if diff_rep.valid and (diff_rep.global_ratio >= 0.0035 or diff_rep.local_ratio >= 0.018):
                            pct = round(max(diff_rep.global_ratio, diff_rep.local_ratio * 0.25) * 100.0, 1)
                            reg = diff_rep.region_label()
                            st.last_reflect_diff_note = (
                                f"[Screen Diff] Last step changed ~{pct}% of screen (active region: {reg})."
                            )
                        elif os_changed:
                            st.last_reflect_diff_note = "[Screen Diff] OS window/focus state updated with minimal pixel change."
                elif eligible and all_ok:
                    st.last_step_had_effect = False
                    st.no_effect_streak += 1
                    cmd_desc = " + ".join(str(getattr(c, "raw", getattr(c, "verb", ""))) for c in cmds)[:80]
                    st.no_effect_cmds.append(cmd_desc)
                    st.last_reflect_diff_note = (
                        "[Screen Diff] WARNING: Last action produced ~0.0% screen pixel change and 0 OS focus/window "
                        "change. Do NOT set task_completed=true unless the goal was already visually satisfied earlier."
                    )

                    if st.no_effect_streak >= st.max_no_effect_streak:
                        st.task_stumbled = True
                        backend.release_held_inputs(executor)
                        recent_seq = " -> ".join(st.no_effect_cmds[-st.max_no_effect_streak :])
                        st.forced_reflect_notes.append(f"3-strike no-effect: {recent_seq}")
                        if len(st.forced_reflect_notes) > 4:
                            del st.forced_reflect_notes[:-4]
                        st.forced_reflect_reason = (
                            f"[3-Strike No-Effect Guard] Fast executor executed {st.no_effect_streak} consecutive GUI "
                            f"actions with ~0% screen pixel change and 0 OS window/focus change ({recent_seq}). "
                            "Stop clicking the same spot in the same way: check if a desktop/list item needs "
                            "`double_click`, if an unfocused background window needs `focus_window`, if a modal dialog "
                            "is blocking input, if tiny controls need `zoom`, or inspect via `run_bash`."
                        )
                        st.pending_fast_feedback = ""
                        st.no_effect_streak = 0
                        st.no_effect_cmds.clear()
                        # Break the current fast burst right after this step so Slow Reflector intervenes immediately!
                        if st.orig_burst_cap is None:
                            st.orig_burst_cap = int(self_rt.cfg.agent.fast_burst_max_steps)
                        self_rt.cfg.agent.fast_burst_max_steps = 1
                        st.burst_override_active = True
                    else:
                        st.pending_fast_feedback = (
                            f"[Action Feedback] Last action (`{cmd_desc}`) produced ~0% screen and OS focus change "
                            f"(no-effect streak: {st.no_effect_streak}/{st.max_no_effect_streak}). "
                            "Verify target coordinates/focus, modal blockers, or whether `double_click` / `zoom` is needed."
                        )
                else:
                    st.last_step_had_effect = False

            return post_fr, is_fresh

        runtime_mod.SkyDiveRuntime._capture_post_action_frame = _patched_capture_post_action_frame

        # 4. Hook `PostActionReflector.evaluate` to restore burst cap and pass 3-strike & changed-region diagnostics.
        orig_reflect_eval = reflector_mod.PostActionReflector.evaluate

        async def _patched_reflect_evaluate(self_ref: Any, *r_args: Any, **r_kwargs: Any) -> Any:
            rt = _REFLECTOR_TO_RUNTIME.get(self_ref) or _ACTIVE_RUNTIME_VAR.get()
            st = _RUNTIME_STATES.get(rt) if rt is not None else None
            if st is not None and rt is not None:
                if st.burst_override_active and st.orig_burst_cap is not None:
                    rt.cfg.agent.fast_burst_max_steps = st.orig_burst_cap
                    st.burst_override_active = False
                if st.forced_reflect_reason:
                    existing_loop = str(r_kwargs.get("loop_note") or "").strip()
                    r_kwargs["loop_note"] = (
                        f"{st.forced_reflect_reason}\n{existing_loop}".strip()
                        if existing_loop
                        else st.forced_reflect_reason
                    )
                    st.forced_reflect_reason = ""
                elif st.no_effect_streak == 0 and st.last_step_had_effect:
                    existing_loop = str(r_kwargs.get("loop_note") or "").strip()
                    if "entered a 1-step repeating loop" in existing_loop:
                        repeated_sig = _extract_1step_loop_sig(existing_loop)
                        sig_verbs = [
                            seg.strip().split(":", 1)[0].split(None, 1)[0].lower()
                            for seg in repeated_sig.split("|")
                            if seg.strip()
                        ]
                        has_click_verb = any(
                            v in ("click", "right_click", "double_click", "long_press") for v in sig_verbs
                        )
                        ambient_dead_click = (
                            has_click_verb
                            and not st.last_step_os_changed
                            and st.last_step_local_ratio < 0.03
                            and (st.last_step_was_dynamic or st.last_step_global_ratio >= 0.0035)
                        )
                        if not ambient_dead_click:
                            r_kwargs["loop_note"] = (
                                f"Fast executor repeated `{repeated_sig}` across consecutive steps and screen pixels/OS state changed after the latest step "
                                "(note: background video or idle animations can also cause pixel diffs). "
                                "Inspect the target control/counter in the latest screenshot: if this repeated action is genuinely advancing toward the goal "
                                "(e.g. scrolling, paging, stepping a counter, or repeated hotkey presses), instruct the fast executor to continue; "
                                "if the target control itself did not advance, switch strategies immediately."
                            )
                if st.last_reflect_diff_note:
                    existing_warn = str(r_kwargs.get("frame_warning") or "").strip()
                    r_kwargs["frame_warning"] = (
                        f"{existing_warn}\n{st.last_reflect_diff_note}\n"
                        if existing_warn
                        else f"{st.last_reflect_diff_note}\n"
                    )
                    st.last_reflect_diff_note = ""
            return await orig_reflect_eval(self_ref, *r_args, **r_kwargs)

        reflector_mod.PostActionReflector.evaluate = _patched_reflect_evaluate

    def on_bridge_init(self, bridge: Any) -> None:
        if not hasattr(bridge, "no_effect_max_streak"):
            bridge.no_effect_max_streak = 3
        if not hasattr(bridge, "adaptive_settle_enabled"):
            bridge.adaptive_settle_enabled = True

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        raw_streak = pf_cfg.get("no_effect_max_streak")
        if isinstance(raw_streak, int) and not isinstance(raw_streak, bool):
            bridge.no_effect_max_streak = max(2, min(10, int(raw_streak)))
        if isinstance(pf_cfg.get("adaptive_settle_enabled"), bool):
            bridge.adaptive_settle_enabled = bool(pf_cfg["adaptive_settle_enabled"])

    def enrich_memory_turn(
        self,
        text: str,
        frame: Any,
        extra_frames: list[Any] | None,
        bridge: Any,
    ) -> str:
        if not text or "[Action Feedback]" in text or "[MODE: FAST_ACTION]" not in text:
            return text
        rt = _ACTIVE_RUNTIME_VAR.get()
        if rt is None and bridge is not None and getattr(bridge, "session", None) is not None:
            rt = getattr(bridge.session, "runtime", None)
        if rt is None and len(_RUNTIME_STATES) == 1:
            st = next(iter(_RUNTIME_STATES.values()))
        else:
            st = _RUNTIME_STATES.get(rt) if rt is not None else None
        if st is None or not st.pending_fast_feedback:
            return text

        note = st.pending_fast_feedback
        _, is_commit = get_enrich_memory_context()
        if is_commit:
            st.pending_fast_feedback = ""
        for anchor in ("Inspect the latest screenshot", "Output ONLY executable action lines"):
            idx = text.find(anchor)
            if idx > 0:
                prefix = text[:idx]
                sep = "" if prefix.endswith("\n") else "\n"
                return prefix + sep + note + "\n" + text[idx:]
        return text + ("" if text.endswith("\n") else "\n") + note + "\n"
