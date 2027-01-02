"""Plugin: OS-agnostic minimalist mouse command surface, anti-stuck lifecycle guards, & Esc gating.

All OS-specific primitives (Win32 `SendInput`, Bézier mouse kinematics, detached `explorer.exe`
process launch, UIPI error rewriting) live strictly inside `os_backend/` per
`docs/miniskydive-upstream-sync.md` §一.2.

Surface philosophy ("Minimalist Prompt, Complete Underlying State Machine"):
  - Zero new mouse tool names added to the AI System Prompt (only tiny optional `[left|right|middle]`
    and `[MS]` parameter tags on existing upstream `click` and `drag`, while redundant `right_click`
    and stateful `mouse_down` / `mouse_up` — like `long_press`, `triple_click`, `middle_click`, and
    `hover` — are hidden from the System Prompt so the model uses unified `click X Y [left|right|middle] [MS]`
    with lower cognitive load, while all legacy verbs remain silently compatible underneath).
  - Tolerant parser + wire translator supporting:
      * `click X Y [left|right|middle] [MS]` (single click, right/middle click, or timed hold-and-release)
      * `drag X1 Y1 X2 Y2 [X3 Y3 ...] [left|right|middle]` + DSML `drag(x, y, x2, y2)` aliases
      * `mouse_down [X Y] [left|right|middle]` & `mouse_up [X Y] [left|right|middle]` (silent compatibility: in-place or drag release, crosshair calibration, and anti-stuck release)
      * Silent parser-only aliases (`right_click`, `middle_click`, `long_press`, `triple_click`, `hover`) without prompt bloat
  - Automatic anti-stuck-button release whenever a task finishes, fails, pauses, aborts, or disconnects.
"""
from __future__ import annotations

import re
from typing import Any

from os_backend import HostOSBackend, get_host_os_backend

from . import BridgePlugin, PluginManager

_BUTTON_NAMES = frozenset({"left", "right", "middle"})


def create_playfast_windows_executor(
    *,
    input_proxy: Any,
    display_target: str,
    click_hover_ms: int = 26,
    click_hold_ms: int = 39,
    os_backend: HostOSBackend | None = None,
) -> Any:
    """Delegate host executor creation through `HostOSBackend`."""
    backend = os_backend or get_host_os_backend()
    return backend.create_executor(
        input_proxy=input_proxy,
        display_target=display_target,
        click_hover_ms=click_hover_ms,
        click_hold_ms=click_hold_ms,
    )


def rewrite_playfast_uipi_error(err: str, *, os_backend: HostOSBackend | None = None) -> str:
    backend = os_backend or get_host_os_backend()
    return backend.rewrite_elevation_error(err)


def shell_open_detached(target: str, *, os_backend: HostOSBackend | None = None) -> bool:
    backend = os_backend or get_host_os_backend()
    return backend.launch_detached(target)


def _split_clean_tokens(body: str) -> list[str]:
    cleaned = re.sub(r"->|→", " ", body)
    return [tok.strip("()[]") for tok in re.split(r"[\s,;，]+", cleaned) if tok.strip("()[]")]


def _extract_button_and_options(
    tokens: list[str],
    *,
    parse_wait_ms: Any,
) -> tuple[list[str], str | None, int | None, int | None]:
    """Separate numeric coordinate tokens from optional `[left|right|middle]`, `[MS]`, and `count=N`."""
    coords: list[str] = []
    btn: str | None = None
    hold_ms: int | None = None
    count: int | None = None

    for raw_tok in tokens:
        low = raw_tok.strip().lower()
        if low in _BUTTON_NAMES:
            btn = low
            continue
        if low.startswith("button="):
            cand = low.split("=", 1)[1].strip()
            if cand in _BUTTON_NAMES:
                btn = cand
                continue
        if low.startswith(("hold=", "ms=", "duration=")):
            val = low.split("=", 1)[1].strip()
            hold_ms = max(40, min(10000, int(parse_wait_ms(val))))
            continue
        if low.startswith(("count=", "clicks=")):
            val = low.split("=", 1)[1].strip()
            count = max(1, min(10, int(round(float(val)))))
            continue
        if low.endswith(("ms", "s")) and re.fullmatch(r"[0-9]+(?:\.[0-9]+)?(?:ms|s)", low):
            hold_ms = max(40, min(10000, int(parse_wait_ms(low))))
            continue
        coords.append(raw_tok)

    return coords, btn, hold_ms, count


class WinDesktopPlugin(BridgePlugin):
    name = "win_desktop"
    wire_verbs = frozenset({"long_press"})

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.actions as actions_pkg
        import skydive_agent.actions.parser as parser_mod
        import skydive_agent.agent.prompts as prompts_mod
        import skydive_agent.agent.runtime as runtime_mod
        import skydive_agent.api.skydive_session as session_mod
        from skydive_agent.types import ActionCommand, ActionResult

        # 1. Minimalist Prompt update: 0 new verb names, 0 extra prose rules — only compact optional tags
        #    on `click` and `drag`, while removing redundant `right_click` and stateful `mouse_down` / `mouse_up`
        #    from the System Prompt (kept silently compatible in parser / DSML / wire / executor / anti-stuck release).
        prompt_tag_replacements = (
            ("     click X Y [left|right|middle]\n", "     click X Y [left|right|middle] [MS]\n"),
            ("     drag X1 Y1 X2 Y2\n", "     drag X1 Y1 X2 Y2 [left|right|middle]\n"),
        )
        prompt_removals = (
            "     right_click X Y\n",
            "     mouse_down X Y [left|right|middle]\n",
            "     mouse_down X Y\n",
            "     mouse_up [X Y]\n",
            "     mouse_up X Y\n",
        )
        tpl = prompts_mod._SYSTEM_PROMPT_TEMPLATE
        tpl_changed = False
        for old_line, new_line in prompt_tag_replacements:
            if new_line not in tpl and old_line in tpl:
                tpl = tpl.replace(old_line, new_line, 1)
                tpl_changed = True
        for rm_line in prompt_removals:
            if rm_line in tpl:
                tpl = tpl.replace(rm_line, "")
                tpl_changed = True
        if tpl_changed:
            prompts_mod._SYSTEM_PROMPT_TEMPLATE = tpl
            prompts_mod.SHARED_SYSTEM_PROMPT = prompts_mod.build_system_prompt("macos")

        # 2. Tolerant parser & DSML translator for full mouse state machine + silent legacy aliases.
        orig_parse_action_line = parser_mod.parse_action_line
        orig_dsml_to_line = parser_mod._dsml_block_to_line

        def _patched_parse_action_line(raw_line: str) -> ActionCommand | None:
            line = parser_mod._clean_line(raw_line)
            if not line or line.startswith("#") or line.startswith("```"):
                return None

            # Intercept enhanced mouse syntax before upstream parser silently drops trailing button/MS/waypoints.
            if not line.startswith("{") and "<" not in line:
                stripped = parser_mod._strip_inline_comment(line).strip()
                parts = stripped.split(None, 1)
                if parts:
                    verb = parts[0].lower()
                    body = parts[1].strip() if len(parts) == 2 else ""

                    if verb in ("click", "right_click", "middle_click"):
                        toks = _split_clean_tokens(body)
                        coords, btn, hold_ms, count = _extract_button_and_options(
                            toks, parse_wait_ms=parser_mod._parse_wait_ms
                        )
                        if len(coords) >= 2:
                            try:
                                x, y = parser_mod._parse_xy(coords[0], coords[1])
                                if len(coords) >= 3 and hold_ms is None:
                                    hold_ms = max(40, min(10000, int(parser_mod._parse_wait_ms(coords[2]))))
                                args: dict[str, Any] = {"x": x, "y": y}
                                out_verb = "click"
                                if verb == "middle_click":
                                    args["button"] = "middle"
                                elif verb == "right_click":
                                    args["button"] = "right"
                                elif btn is not None:
                                    args["button"] = btn
                                if hold_ms is not None:
                                    args["ms"] = hold_ms
                                if count is not None and count > 1:
                                    args["count"] = count
                                return ActionCommand(verb=out_verb, args=args, raw=stripped)
                            except (ValueError, TypeError, OverflowError):
                                pass

                    elif verb == "drag":
                        toks = _split_clean_tokens(body)
                        coords, btn, _, _ = _extract_button_and_options(
                            toks, parse_wait_ms=parser_mod._parse_wait_ms
                        )
                        if len(coords) >= 4 and len(coords) % 2 == 0:
                            try:
                                pts = [list(parser_mod._parse_xy(coords[i], coords[i + 1])) for i in range(0, len(coords), 2)]
                                args = {
                                    "x1": pts[0][0],
                                    "y1": pts[0][1],
                                    "x2": pts[-1][0],
                                    "y2": pts[-1][1],
                                }
                                if len(pts) >= 3:
                                    args["points"] = pts
                                if btn is not None:
                                    args["button"] = btn
                                return ActionCommand(verb="drag", args=args, raw=stripped)
                            except (ValueError, TypeError, OverflowError):
                                pass

                    elif verb in ("mouse_down", "mouse_up"):
                        toks = _split_clean_tokens(body)
                        coords, btn, _, _ = _extract_button_and_options(
                            toks, parse_wait_ms=parser_mod._parse_wait_ms
                        )
                        try:
                            if len(coords) == 0:
                                args = {"button": btn} if btn is not None else {}
                                return ActionCommand(verb=verb, args=args, raw=stripped)
                            if len(coords) >= 2:
                                x, y = parser_mod._parse_xy(coords[0], coords[1])
                                args = {"x": x, "y": y}
                                if btn is not None:
                                    args["button"] = btn
                                return ActionCommand(verb=verb, args=args, raw=stripped)
                        except (ValueError, TypeError, OverflowError):
                            pass

                    elif verb in ("move", "hover"):
                        toks = _split_clean_tokens(body)
                        coords, _, hold_ms, _ = _extract_button_and_options(
                            toks, parse_wait_ms=parser_mod._parse_wait_ms
                        )
                        if len(coords) >= 2:
                            try:
                                x, y = parser_mod._parse_xy(coords[0], coords[1])
                                if len(coords) >= 3 and hold_ms is None:
                                    hold_ms = max(20, min(10000, int(parser_mod._parse_wait_ms(coords[2]))))
                                elif verb == "hover" and hold_ms is None:
                                    hold_ms = 350
                                args = {"x": x, "y": y}
                                if hold_ms is not None:
                                    args["ms"] = hold_ms
                                return ActionCommand(verb="move", args=args, raw=stripped)
                            except (ValueError, TypeError, OverflowError):
                                pass

                    elif verb == "triple_click":
                        toks = _split_clean_tokens(body)
                        coords, btn, _, _ = _extract_button_and_options(
                            toks, parse_wait_ms=parser_mod._parse_wait_ms
                        )
                        if len(coords) >= 2:
                            try:
                                x, y = parser_mod._parse_xy(coords[0], coords[1])
                                args = {"x": x, "y": y, "count": 3}
                                if btn is not None:
                                    args["button"] = btn
                                return ActionCommand(verb="click", args=args, raw=stripped)
                            except (ValueError, TypeError, OverflowError):
                                pass

                    elif verb in ("long_press", "long_click"):
                        toks = _split_clean_tokens(body)
                        coords, btn, hold_ms, _ = _extract_button_and_options(
                            toks, parse_wait_ms=parser_mod._parse_wait_ms
                        )
                        if len(coords) >= 2:
                            try:
                                x, y = parser_mod._parse_xy(coords[0], coords[1])
                                ms = hold_ms
                                if ms is None:
                                    ms = int(parser_mod._parse_wait_ms(coords[2])) if len(coords) >= 3 else 550
                                ms = max(40, min(10000, ms))
                                args = {"x": x, "y": y, "ms": ms}
                                if btn is not None:
                                    args["button"] = btn
                                return ActionCommand(verb="long_press", args=args, raw=stripped)
                            except (ValueError, TypeError, OverflowError):
                                return None

            return orig_parse_action_line(raw_line)

        dsml_pat = getattr(parser_mod, "_DSML", r"(?:｜｜DSML｜｜|\|\|DSML\|\||[｜|]DSML[｜|])")
        dsml_param_re = re.compile(
            rf'<{dsml_pat}\s*parameter\s+name=["\']([A-Za-z0-9_]+)["\'][^>]*>(.*?)</{dsml_pat}\s*parameter\s*>',
            re.DOTALL,
        )

        def _patched_dsml_to_line(verb: str, inner: str) -> str | None:
            params = {k.strip().lower(): v.strip() for k, v in dsml_param_re.findall(inner)}
            v = verb.strip().lower()
            if v == "drag":
                x1 = params.get("x1", params.get("x", params.get("start_x")))
                y1 = params.get("y1", params.get("y", params.get("start_y")))
                x2 = params.get("x2", params.get("end_x"))
                y2 = params.get("y2", params.get("end_y"))
                btn = params.get("button", "").strip().lower()
                if x1 is not None and y1 is not None and x2 is not None and y2 is not None:
                    suffix = f" {btn}" if btn in _BUTTON_NAMES else ""
                    return f"drag {x1} {y1} {x2} {y2}{suffix}"
            if v in ("right_click", "middle_click"):
                x_val = params.get("x", params.get("cx"))
                y_val = params.get("y", params.get("cy"))
                ms_val = params.get("ms", params.get("hold", params.get("duration")))
                btn_name = "right" if v == "right_click" else "middle"
                if x_val is not None and y_val is not None:
                    extra = f" {ms_val}" if ms_val is not None else ""
                    return f"click {x_val} {y_val} {btn_name}{extra}"
            if v == "click":
                x_val = params.get("x", params.get("cx"))
                y_val = params.get("y", params.get("cy"))
                btn = params.get("button", "").strip().lower()
                ms_val = params.get("ms", params.get("hold", params.get("duration")))
                if x_val is not None and y_val is not None and (btn in _BUTTON_NAMES or ms_val is not None):
                    extra = []
                    if btn in _BUTTON_NAMES:
                        extra.append(btn)
                    if ms_val is not None:
                        extra.append(str(ms_val))
                    return f"click {x_val} {y_val} {' '.join(extra)}".strip()
            if v in ("mouse_down", "mouse_up"):
                x_val = params.get("x")
                y_val = params.get("y")
                btn = params.get("button", "").strip().lower()
                b_part = f" {btn}" if btn in _BUTTON_NAMES else ""
                if x_val is not None and y_val is not None:
                    return f"{v} {x_val} {y_val}{b_part}"
                return f"{v}{b_part}".strip()
            if v in ("long_press", "long_click"):
                x_val = params.get("x", params.get("cx"))
                y_val = params.get("y", params.get("cy"))
                if x_val is not None and y_val is not None:
                    ms_val = params.get("ms", params.get("duration", "550"))
                    btn = params.get("button", "").strip().lower()
                    b_part = f" {btn}" if btn in _BUTTON_NAMES else ""
                    return f"long_press {x_val} {y_val} {ms_val}{b_part}"
            return orig_dsml_to_line(verb, inner)

        parser_mod.parse_action_line = _patched_parse_action_line
        parser_mod._dsml_block_to_line = _patched_dsml_to_line
        actions_pkg.parse_action_line = _patched_parse_action_line
        runtime_mod.parse_action_line = _patched_parse_action_line
        try:
            import skydive_agent.llm.realtime_bridge as realtime_mod

            realtime_mod.parse_action_line = _patched_parse_action_line
            orig_build_rt_prompt = getattr(realtime_mod, "build_realtime_system_prompt", None)
            if callable(orig_build_rt_prompt) and not getattr(orig_build_rt_prompt, "_pf_minimalist_patched", False):
                def _patched_build_realtime_system_prompt() -> str:
                    rt_prompt = orig_build_rt_prompt()
                    rt_prompt = rt_prompt.replace("  click X Y left\n", "  click X Y [left|right|middle] [MS]\n", 1)
                    rt_prompt = rt_prompt.replace("  drag X1 Y1 X2 Y2\n", "  drag X1 Y1 X2 Y2 [left|right|middle]\n", 1)
                    rt_prompt = rt_prompt.replace("  right_click X Y\n", "")
                    return rt_prompt

                _patched_build_realtime_system_prompt._pf_minimalist_patched = True  # type: ignore[attr-defined]
                realtime_mod.build_realtime_system_prompt = _patched_build_realtime_system_prompt
        except Exception:
            pass

        # 3. Preserve optional `button`, `ms`, `count`, multi-point `drag`, and `mouse_down`/`mouse_up` over wire.
        orig_translate = session_mod.translate_command_to_skydive

        def _patched_translate(
            cmd: ActionCommand,
            frame: Any,
            *,
            display_id: int = 0,
            coord_space: str = "normalized",
            model_frame: Any = None,
        ) -> tuple[str | None, dict[str, Any] | None]:
            v = cmd.verb.lower()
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

            if v == "move" and "ms" in args:
                px, py = _px(args["x"], args["y"])
                ms = max(20, min(10000, int(args["ms"])))
                return f"move {px} {py} {ms}", {"x": px, "y": py, "display": display_id}

            if v == "click" and ("ms" in args or "count" in args):
                px, py = _px(args["x"], args["y"])
                btn = str(args.get("button", "left")).lower()
                parts = [f"click {px} {py}"]
                if btn in _BUTTON_NAMES and btn != "left":
                    parts.append(btn)
                if "ms" in args:
                    parts.append(f"hold={max(40, min(10000, int(args['ms'])))}")
                if "count" in args and int(args["count"]) > 1:
                    parts.append(f"count={max(2, min(10, int(args['count'])))}")
                return " ".join(parts), {"x": px, "y": py, "display": display_id}

            if v == "right_click" and "ms" in args:
                px, py = _px(args["x"], args["y"])
                ms = max(40, min(10000, int(args["ms"])))
                return f"click {px} {py} right hold={ms}", {"x": px, "y": py, "display": display_id}

            if v == "drag" and ("button" in args or "points" in args):
                btn = str(args.get("button", "left")).lower()
                raw_pts = args.get("points")
                if isinstance(raw_pts, list) and len(raw_pts) >= 3:
                    mapped = [_px(p[0], p[1]) for p in raw_pts if isinstance(p, (list, tuple)) and len(p) >= 2]
                    if len(mapped) >= 2:
                        flat = " ".join(f"{px} {py}" for px, py in mapped)
                        suffix = f" {btn}" if (btn in _BUTTON_NAMES and btn != "left") else ""
                        return f"drag {flat}{suffix}", {"x": mapped[0][0], "y": mapped[0][1], "display": display_id}
                x1, y1 = _px(args["x1"], args["y1"])
                x2, y2 = _px(args["x2"], args["y2"])
                suffix = f" {btn}" if (btn in _BUTTON_NAMES and btn != "left") else ""
                return f"drag {x1} {y1} {x2} {y2}{suffix}", {"x": x1, "y": y1, "display": display_id}

            if v == "long_press":
                px, py = _px(args["x"], args["y"])
                ms = max(40, min(10000, int(args.get("ms", 550))))
                btn = str(args.get("button", "left")).lower()
                suffix = f" {btn}" if (btn in _BUTTON_NAMES and btn != "left") else ""
                return f"long_press {px} {py} {ms}{suffix}", {"x": px, "y": py, "display": display_id}

            if v in ("mouse_down", "mouse_up"):
                btn = str(args.get("button", "")).lower()
                suffix = f" {btn}" if btn in _BUTTON_NAMES else ""
                if "x" in args and "y" in args:
                    px, py = _px(args["x"], args["y"])
                    return f"{v} {px} {py}{suffix}", {"x": px, "y": py, "display": display_id}
                return f"{v}{suffix}", None

            return orig_translate(
                cmd,
                frame,
                display_id=display_id,
                coord_space=coord_space,
                model_frame=model_frame,
            )

        session_mod.translate_command_to_skydive = _patched_translate

        # 4. Include `mouse_down`, `mouse_up` (with coordinates), and `long_press` in red crosshair calibration.
        orig_annotate = runtime_mod.SkyDiveRuntime._annotate_pointer_marker

        def _patched_annotate_pointer_marker(
            frame: Any,
            step_results: list[Any],
            *,
            coord_space: str = "pixel",
        ) -> tuple[Any, tuple[int, int] | None]:
            try:
                from . import roi_zoom as roi_zoom_mod
            except Exception:
                roi_zoom_mod = None
            adapted: list[Any] = []
            changed = False
            for r in step_results:
                rv = r.command.verb.lower()
                ra = r.command.args
                if rv in ("long_press", "mouse_down", "mouse_up") and "x" in ra and "y" in ra:
                    proxy_cmd = ActionCommand(verb="click", args={"x": ra["x"], "y": ra["y"]}, raw=r.command.raw)
                    if roi_zoom_mod is not None:
                        act_fr = roi_zoom_mod.get_cmd_action_frame(r.command)
                        if act_fr is not None:
                            roi_zoom_mod.record_cmd_action_frame(proxy_cmd, act_fr)
                    adapted.append(
                        ActionResult(
                            command=proxy_cmd,
                            ok=r.ok,
                            error=r.error,
                            elapsed_ms=r.elapsed_ms,
                            simulated=r.simulated,
                        )
                    )
                    changed = True
                else:
                    adapted.append(r)
            return orig_annotate(frame, adapted if changed else step_results, coord_space=coord_space)

        runtime_mod.SkyDiveRuntime._annotate_pointer_marker = staticmethod(_patched_annotate_pointer_marker)

        # 5. Delegate OS-level executor hooks (e.g. out-of-process `open_app` / `open_url`) to `HostOSBackend`.
        get_host_os_backend().install_executor_hooks(
            backend_getter=lambda: (
                getattr(manager.active_bridge, "os_backend", None)
                if manager.active_bridge is not None
                else None
            )
            or get_host_os_backend()
        )

    @staticmethod
    def _release_bridge_held_inputs(bridge: Any) -> None:
        backend = getattr(bridge, "os_backend", None) or get_host_os_backend()
        backend.release_held_inputs(getattr(bridge, "executor", None))

    def on_bridge_init(self, bridge: Any) -> None:
        if not hasattr(bridge, "click_hover_ms"):
            bridge.click_hover_ms = 26
        if not hasattr(bridge, "click_hold_ms"):
            bridge.click_hold_ms = 39
        if not hasattr(bridge, "remote_esc_stop"):
            bridge.remote_esc_stop = False

    def on_bridge_stop(self, bridge: Any) -> None:
        self._release_bridge_held_inputs(bridge)

    def on_bridge_session_ready(self, bridge: Any, session: Any) -> None:
        orig_on_esc = getattr(session, "_on_global_esc", None)
        if callable(orig_on_esc):
            def _gated_on_esc(is_double: bool) -> None:
                if not getattr(bridge, "protect_self", False) and not getattr(bridge, "remote_esc_stop", False):
                    return
                self._release_bridge_held_inputs(bridge)
                goal_plugin = bridge.plugins.get("goal_supervisor")
                if goal_plugin is not None and hasattr(goal_plugin, "pause_if_running"):
                    goal_plugin.pause_if_running(bridge)
                orig_on_esc(is_double)

            session._on_global_esc = _gated_on_esc

    async def on_client_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        raw_text: str,
    ) -> bool:
        if etype in ("computer.input.nack", "goal.pause", "goal.clear"):
            self._release_bridge_held_inputs(bridge)
        return False

    def on_server_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        msg: dict[str, Any],
    ) -> bool:
        if etype == "task.outcome":
            self._release_bridge_held_inputs(bridge)
        return False

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        raw_hover = pf_cfg.get("click_hover_ms")
        if isinstance(raw_hover, int) and not isinstance(raw_hover, bool):
            bridge.click_hover_ms = max(0, min(300, int(raw_hover)))
            if bridge.executor is not None and hasattr(bridge.executor, "click_hover_ms"):
                bridge.executor.click_hover_ms = bridge.click_hover_ms
        raw_hold = pf_cfg.get("click_hold_ms")
        if isinstance(raw_hold, int) and not isinstance(raw_hold, bool):
            bridge.click_hold_ms = max(0, min(300, int(raw_hold)))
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
