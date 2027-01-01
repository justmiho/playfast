"""Plugin: 1:1 Native-Pixel ROI Close-Up Inspection (`zoom` / `zoom_out`).

Allows the vision model to inspect dense menus, tiny buttons, or ultrawide screens at
1:1 native desktop pixels without opening external image tools, click directly in local
cropped coordinates, remap controller HUD overlays & verification crosshairs back onto
the full monitor, and automatically restore full-screen view afterward.
"""
from __future__ import annotations

import asyncio
from dataclasses import replace
import re
import time
from typing import Any

from os_backend import HostOSBackend, get_host_os_backend

from . import BridgePlugin, PluginManager

_ROI_BOUNDS_TO_MONITOR: dict[tuple[int, int, int, int], tuple[int, int, int, int]] = {}
_ROI_DISPLAY_BOUNDS_TO_MONITOR: dict[tuple[str, tuple[int, int, int, int]], tuple[int, int, int, int]] = {}
_CMD_ACTION_FRAMES: dict[int, tuple[Any, Any]] = {}


def register_roi_bounds(
    roi_bounds: tuple[int, int, int, int],
    monitor_bounds: tuple[int, int, int, int],
    *,
    display_id: str = "",
) -> None:
    if roi_bounds == monitor_bounds:
        return
    if len(_ROI_BOUNDS_TO_MONITOR) >= 128 and roi_bounds not in _ROI_BOUNDS_TO_MONITOR:
        _ROI_BOUNDS_TO_MONITOR.pop(next(iter(_ROI_BOUNDS_TO_MONITOR)))
    _ROI_BOUNDS_TO_MONITOR[roi_bounds] = monitor_bounds
    did = str(display_id or "").strip()
    if did:
        dkey = (did, roi_bounds)
        if len(_ROI_DISPLAY_BOUNDS_TO_MONITOR) >= 128 and dkey not in _ROI_DISPLAY_BOUNDS_TO_MONITOR:
            _ROI_DISPLAY_BOUNDS_TO_MONITOR.pop(next(iter(_ROI_DISPLAY_BOUNDS_TO_MONITOR)))
        _ROI_DISPLAY_BOUNDS_TO_MONITOR[dkey] = monitor_bounds


def get_parent_monitor_for_roi(
    bounds: tuple[int, int, int, int],
    *,
    display_id: str = "",
) -> tuple[int, int, int, int] | None:
    did = str(display_id or "").strip()
    if did:
        hit = _ROI_DISPLAY_BOUNDS_TO_MONITOR.get((did, bounds))
        if hit is not None:
            return hit
    return _ROI_BOUNDS_TO_MONITOR.get(bounds)


def record_cmd_action_frame(cmd: Any, frame: Any) -> None:
    if cmd is None or frame is None:
        return
    key = id(cmd)
    if len(_CMD_ACTION_FRAMES) >= 256 and key not in _CMD_ACTION_FRAMES:
        _CMD_ACTION_FRAMES.pop(next(iter(_CMD_ACTION_FRAMES)))
    _CMD_ACTION_FRAMES[key] = (cmd, frame)


def get_cmd_action_frame(cmd: Any) -> Any:
    if cmd is None:
        return None
    entry = _CMD_ACTION_FRAMES.get(id(cmd))
    if entry is None:
        return None
    stored_cmd, stored_frame = entry
    if stored_cmd is not cmd:
        return None
    return stored_frame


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
            # 1080p -> 730x562, 2K -> 973x749, 4K -> 1280x800 (keeps true 1:1 pixels without becoming cramped at 200% DPI)
            crop_w = min(mon_w, max(640, min(1280, int(round(mon_w * 0.38)))))
            crop_h = min(mon_h, max(420, min(800, int(round(mon_h * 0.52)))))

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
    os_backend: HostOSBackend | None = None,
) -> tuple[Any, tuple[int, int, int, int]]:
    """Crop a 1:1 native-pixel monitor image to `roi_bounds` via `HostOSBackend`."""
    backend = os_backend or get_host_os_backend()
    return backend.crop_roi_image(raw_image, roi_bounds, max_edge=max_edge)


def capture_windows_roi_image(
    *,
    display_target: str,
    roi_bounds: tuple[int, int, int, int],
    max_edge: int,
    os_backend: HostOSBackend | None = None,
) -> tuple[Any, tuple[int, int, int, int]]:
    backend = os_backend or get_host_os_backend()
    return backend.capture_roi_image(
        display_target=display_target,
        roi_bounds=roi_bounds,
        max_edge=max_edge,
    )


def format_roi_memory_note(text: str, frame: Any, extra_frames: list[Any] | None) -> str:
    active_fr = extra_frames[-1] if extra_frames else frame
    if active_fr is None or "Zoomed 1:1 ROI active" in text:
        return text
    db = getattr(active_fr, "display_bounds", None)
    if db is None:
        return text
    b_key = (int(db[0]), int(db[1]), int(db[2]), int(db[3]))
    mon = get_parent_monitor_for_roi(b_key, display_id=str(getattr(active_fr, "display_id", "") or ""))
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


class RoiZoomPlugin(BridgePlugin):
    name = "roi_zoom"
    wire_verbs = frozenset({"zoom", "zoom_out"})

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.actions as actions_pkg
        import skydive_agent.actions.parser as parser_mod
        import skydive_agent.agent.prompts as prompts_mod
        import skydive_agent.agent.runtime as runtime_mod
        import skydive_agent.api.skydive_session as session_mod
        from skydive_agent.types import ActionCommand, ActionResult

        # 1. Inject `zoom` / `zoom_out` syntax & rules into the shared immutable System Prompt.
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

        dsml_pat = getattr(parser_mod, "_DSML", r"(?:｜｜DSML｜｜|\|\|DSML\|\||[｜|]DSML[｜|])")
        dsml_param_re = re.compile(
            rf'<{dsml_pat}\s*parameter\s+name=["\']([A-Za-z0-9_]+)["\'][^>]*>(.*?)</{dsml_pat}\s*parameter\s*>',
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
            is_android = self_exec._session._resolved_target() == "android"
            use_frame = frame if is_android else (self_exec._session.latest_app_frame or frame)
            exec_cmd = cmd
            verb = cmd.verb.lower()
            did_remap = False
            if (
                not is_android
                and verb in (
                    "stroke", "circle", "ellipse", "mouse_down", "mouse_up",
                    "click", "double_click", "right_click", "long_press",
                    "drag", "move", "scroll",
                )
                and frame is not None
                and use_frame is not None
                and getattr(frame, "display_bounds", None) is not None
                and getattr(use_frame, "display_bounds", None) is not None
                and (
                    frame.display_bounds != use_frame.display_bounds
                    or (frame.width, frame.height) != (use_frame.width, use_frame.height)
                )
            ):
                cspace = str(self_exec._session.runtime.cfg.agent.coord_space or "pixel")
                remapped_args = dict(cmd.args)
                if all(k in remapped_args for k in ("x1", "y1", "x2", "y2")):
                    remapped_args["x1"], remapped_args["y1"] = remap_point_between_frames(
                        remapped_args["x1"], remapped_args["y1"], frame, use_frame, coord_space=cspace
                    )
                    remapped_args["x2"], remapped_args["y2"] = remap_point_between_frames(
                        remapped_args["x2"], remapped_args["y2"], frame, use_frame, coord_space=cspace
                    )
                    did_remap = True
                elif "x" in remapped_args and "y" in remapped_args:
                    remapped_args["x"], remapped_args["y"] = remap_point_between_frames(
                        remapped_args["x"], remapped_args["y"], frame, use_frame, coord_space=cspace
                    )
                    did_remap = True
                elif "cx" in remapped_args and "cy" in remapped_args:
                    remapped_args["cx"], remapped_args["cy"] = remap_point_between_frames(
                        remapped_args["cx"], remapped_args["cy"], frame, use_frame, coord_space=cspace
                    )
                    did_remap = True
                elif "points" in remapped_args and isinstance(remapped_args["points"], list):
                    remapped_args["points"] = [
                        list(remap_point_between_frames(pt[0], pt[1], frame, use_frame, coord_space=cspace))
                        if isinstance(pt, (list, tuple)) and len(pt) >= 2 else pt
                        for pt in remapped_args["points"]
                    ]
                    did_remap = True
                if did_remap:
                    exec_cmd = ActionCommand(verb=cmd.verb, args=remapped_args, raw=cmd.raw)
            record_cmd_action_frame(cmd, frame or use_frame)
            if exec_cmd is not cmd:
                record_cmd_action_frame(exec_cmd, use_frame)
            res = await orig_wire_execute(self_exec, exec_cmd, use_frame if did_remap else frame)
            if exec_cmd is not cmd and res.command is exec_cmd:
                res = ActionResult(
                    command=cmd,
                    ok=res.ok,
                    error=res.error,
                    elapsed_ms=res.elapsed_ms,
                    simulated=res.simulated,
                )
            return res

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
                act_fr = get_cmd_action_frame(r.command)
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
                record_cmd_action_frame(mapped_cmd, act_fr)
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

    def enrich_memory_turn(
        self,
        text: str,
        frame: Any,
        extra_frames: list[Any] | None,
        bridge: Any,
    ) -> str:
        return format_roi_memory_note(text, frame, extra_frames)

    def on_server_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        msg: dict[str, Any],
    ) -> bool:
        if etype == "task.outcome" and getattr(bridge, "active_roi", None) is not None:
            bridge._reset_roi_state()
            asyncio.create_task(bridge.upload_fresh_baseline())
        return False

    async def on_wire_command(
        self,
        bridge: Any,
        cmd: Any,
        item: dict[str, Any],
    ) -> tuple[bool, bool, str | None]:
        if cmd.verb == "zoom":
            backend = getattr(bridge, "os_backend", None) or get_host_os_backend()
            try:
                mon = bridge.latest_monitor_bounds
                locked_target = str(getattr(bridge.latest_frame, "display_id", "") or "").strip()
                if mon is None or not locked_target:
                    mi = backend.resolve_display(bridge.effective_display_target())
                    if mon is None:
                        mon = (int(mi["left"]), int(mi["top"]), int(mi["width"]), int(mi["height"]))
                        bridge.latest_monitor_bounds = mon
                    if not locked_target:
                        locked_target = str(mi.get("id") or "").strip()
                bridge.active_roi = compute_roi_bounds(cmd.args, bridge.latest_frame, mon)
                bridge.active_roi_display_target = locked_target
                bridge._roi_exit_pending_at = 0.0
                bridge.screen_capture.reset()
                return True, True, None
            except Exception as exc:
                return True, False, f"zoom_failed: {exc}"
        if cmd.verb == "zoom_out":
            bridge._reset_roi_state()
            return True, True, None
        return False, False, None

    def on_after_pointer_command(self, bridge: Any, verb: str, ok: bool) -> None:
        if ok and getattr(bridge, "active_roi", None) is not None and verb in (
            "click", "double_click", "right_click", "long_press", "drag", "mouse_up"
        ):
            bridge.active_roi = None
            bridge.active_roi_display_target = ""
            bridge._roi_exit_pending_at = time.monotonic()
            bridge.screen_capture.reset()


def sanitize_roi_exec_frame(
    frame: Any,
    display_target: str,
    os_backend: HostOSBackend | None = None,
) -> tuple[Any, str | None]:
    """Verify parent monitor of a zoomed ROI frame and strip `display_id` for host executor."""
    if frame is None or getattr(frame, "display_bounds", None) is None:
        return frame, None
    fb = (
        int(frame.display_bounds[0]),
        int(frame.display_bounds[1]),
        int(frame.display_bounds[2]),
        int(frame.display_bounds[3]),
    )
    frame_did = str(getattr(frame, "display_id", "") or "").strip()
    parent_mon = get_parent_monitor_for_roi(fb, display_id=frame_did)
    if parent_mon is None or parent_mon == fb:
        return frame, None

    backend = os_backend or get_host_os_backend()
    # In multi-monitor "auto" mode, validate against the zoomed frame's own locked source display
    # so the physical cursor moving to another screen cannot spuriously reject a valid ROI click.
    raw_target = str(display_target or "").strip()
    effective_target = frame_did if (frame_did and (not raw_target or raw_target.lower() == "auto")) else raw_target
    cur_mon = backend.resolve_display(effective_target or "auto")
    cur_bounds = (
        int(cur_mon["left"]),
        int(cur_mon["top"]),
        int(cur_mon["width"]),
        int(cur_mon["height"]),
    )
    if (frame_did and str(cur_mon["id"]) != frame_did) or cur_bounds != parent_mon:
        return frame, "display_mismatch"
    return replace(frame, display_id=""), None
