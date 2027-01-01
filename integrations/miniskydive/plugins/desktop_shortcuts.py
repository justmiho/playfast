"""Plugin: Cross-platform native desktop shortcuts (`focus_window` / `paste`).

Strictly OS-agnostic (`docs/miniskydive-upstream-sync.md` §一.2): delegates window
activation and clipboard writing to `HostOSBackend` (`os_backend/`), and dispatches
the platform paste shortcut through Playfast's host `ActionExecutor`.
"""
from __future__ import annotations

import asyncio
import json
import re
from typing import Any

from os_backend import get_host_os_backend

from . import BridgePlugin, PluginManager


_RAW_UNESCAPED_WIN_PATH_RE = re.compile(r"^(?:[A-Za-z]:\\(?!\\)|\\\\[^\\]+\\(?!\\))")
_DOUBLE_ESCAPE_RE = re.compile(r'\\(["\\nrt])')
_SINGLE_ESCAPE_RE = re.compile(r"\\(['\\nrt])")
_ESCAPE_MAP = {'"': '"', "'": "'", "\\": "\\", "n": "\n", "r": "\r", "t": "\t"}


def _unquote_arg(raw_body: str) -> str:
    body = raw_body.strip()
    if not body:
        return ""
    if body[0] == '"' and body[-1] == '"' and len(body) >= 2:
        inner = body[1:-1]
        # Intercept unescaped raw Windows paths (e.g. `C:\temp\new\report.txt`) BEFORE json.loads,
        # which would otherwise turn `\t`, `\n`, `\r`, `\b`, `\f` into control characters.
        if _RAW_UNESCAPED_WIN_PATH_RE.match(inner):
            return inner.replace(r"\"", '"')
        try:
            val = json.loads(body)
            if isinstance(val, str):
                return val
        except Exception:
            pass
        return _DOUBLE_ESCAPE_RE.sub(lambda m: _ESCAPE_MAP[m.group(1)], inner)
    if body[0] == "'" and body[-1] == "'" and len(body) >= 2:
        inner = body[1:-1]
        if _RAW_UNESCAPED_WIN_PATH_RE.match(inner):
            return inner.replace(r"\'", "'")
        return _SINGLE_ESCAPE_RE.sub(lambda m: _ESCAPE_MAP[m.group(1)], inner)
    return body


class DesktopShortcutsPlugin(BridgePlugin):
    """Provides `focus_window "Title or App"` and `paste "text"` across OS backends."""

    name = "desktop_shortcuts"
    wire_verbs = frozenset({"focus_window", "paste"})

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.actions as actions_pkg
        import skydive_agent.actions.parser as parser_mod
        import skydive_agent.agent.prompts as prompts_mod
        import skydive_agent.agent.runtime as runtime_mod
        import skydive_agent.api.skydive_session as session_mod
        from skydive_agent.types import ActionCommand

        # 1. Inject concise command lines & usage rule into shared immutable System Prompt.
        cmd_anchor = '     open_url "https://..."\n'
        cmd_addition = (
            '     focus_window "Title or App"  (bring an already-open background/minimized window to foreground directly)\n'
            '     paste "text"                 (instant clipboard paste for CJK, URLs, paths, or long text without IME interference)\n'
        )
        tpl = prompts_mod._SYSTEM_PROMPT_TEMPLATE
        changed = False
        if 'focus_window "Title or App"' not in tpl and cmd_anchor in tpl:
            tpl = tpl.replace(cmd_anchor, cmd_anchor + cmd_addition, 1)
            changed = True

        rule_anchor = 'Once the updated screenshot confirms the goal is achieved, emit `done "brief summary"` (with an optional `say "..."`).\n'
        rule_addition = (
            '   - **Window Activation & Direct Paste (`focus_window` / `paste`)**: When `[OS Desktop State]` / `[OS Δ]` shows the target app or window is already open in background windows, emit `focus_window "Title or App"` instead of hunting desktop/taskbar icons. When entering CJK text, file paths, URLs, code, or multi-word strings (especially under `IME: CJK`), prefer `paste "text"` over `type "text"`.\n'
        )
        if "Window Activation & Direct Paste" not in tpl and rule_anchor in tpl:
            tpl = tpl.replace(rule_anchor, rule_anchor + rule_addition, 1)
            changed = True

        if changed:
            prompts_mod._SYSTEM_PROMPT_TEMPLATE = tpl
            prompts_mod.SHARED_SYSTEM_PROMPT = prompts_mod.build_system_prompt("macos")

        # 2. Extend action line parser & DSML fallback with `focus_window` and `paste`.
        orig_parse_action_line = parser_mod.parse_action_line
        orig_dsml_to_line = parser_mod._dsml_block_to_line

        def _patched_parse_action_line(raw_line: str) -> ActionCommand | None:
            line = parser_mod._clean_line(raw_line)
            if line and not line.startswith(("#", "```", "{", "<")):
                parts = line.split(None, 1)
                if parts:
                    verb = parts[0].lower()
                    body = parts[1] if len(parts) == 2 else ""
                    body_s = body.strip()
                    is_quoted_body = len(body_s) >= 2 and body_s[0] in ('"', "'") and body_s[-1] == body_s[0]
                    if is_quoted_body or ("DSML|" not in line and "DSML｜" not in line):
                        if verb in ("focus_window", "activate_window"):
                            if not body_s.startswith(('"', "'")):
                                body = parser_mod._strip_inline_comment(body)
                            query = _unquote_arg(body).strip()
                            if query:
                                return ActionCommand(verb="focus_window", args={"query": query}, raw=line)
                        elif verb == "paste":
                            text_val = _unquote_arg(body)
                            if text_val != "":
                                return ActionCommand(verb="paste", args={"text": text_val}, raw=line)
            return orig_parse_action_line(raw_line)

        dsml_pat = getattr(parser_mod, "_DSML", r"(?:｜｜DSML｜｜|\|\|DSML\|\||[｜|]DSML[｜|])")
        dsml_param_re = re.compile(
            rf'<{dsml_pat}\s*parameter\s+name=["\']([A-Za-z0-9_]+)["\'][^>]*>(.*?)</{dsml_pat}\s*parameter\s*>',
            re.DOTALL,
        )

        def _patched_dsml_to_line(verb: str, inner: str) -> str | None:
            params = {k.strip().lower(): v for k, v in dsml_param_re.findall(inner)}
            v = verb.strip().lower()
            if v in ("focus_window", "activate_window"):
                q = (
                    params.get("query")
                    or params.get("title")
                    or params.get("app")
                    or params.get("window")
                    or params.get("name")
                    or ""
                ).strip()
                if q:
                    return f"focus_window {json.dumps(q, ensure_ascii=False)}"
            if v == "paste":
                raw_t = params.get("text")
                if raw_t is None:
                    raw_t = params.get("content", params.get("value"))
                if raw_t is not None and raw_t != "":
                    return f"paste {json.dumps(raw_t, ensure_ascii=False)}"
            return orig_dsml_to_line(verb, inner)

        parser_mod.parse_action_line = _patched_parse_action_line
        parser_mod._dsml_block_to_line = _patched_dsml_to_line
        actions_pkg.parse_action_line = _patched_parse_action_line
        runtime_mod.parse_action_line = _patched_parse_action_line
        try:
            import skydive_agent.llm.realtime_bridge as realtime_mod

            realtime_mod.parse_action_line = _patched_parse_action_line
        except Exception:
            pass

        # 3. Extend wire translator so `focus_window` and `paste` round-trip losslessly via JSON quoting.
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
            if v == "focus_window":
                q = str(cmd.args.get("query", "")).strip()
                return f"focus_window {json.dumps(q, ensure_ascii=False)}", None
            if v == "paste":
                t = str(cmd.args.get("text", ""))
                return f"paste {json.dumps(t, ensure_ascii=False)}", None
            return orig_translate(
                cmd,
                frame,
                display_id=display_id,
                coord_space=coord_space,
                model_frame=model_frame,
            )

        session_mod.translate_command_to_skydive = _patched_translate

    async def on_wire_command(
        self,
        bridge: Any,
        cmd: Any,
        item: dict[str, Any],
    ) -> tuple[bool, bool, str | None]:
        verb = cmd.verb.lower()
        if verb not in self.wire_verbs:
            return False, False, None

        backend = getattr(bridge, "os_backend", None) or get_host_os_backend()
        executor = getattr(bridge, "executor", None)

        if verb == "focus_window":
            query = str(cmd.args.get("query", "")).strip()
            if not query:
                return True, False, "empty_window_query"
            backend.release_held_inputs(executor)
            if hasattr(backend, "focus_window_status"):
                matched, focus_err = await asyncio.to_thread(backend.focus_window_status, query)
            else:
                matched = await asyncio.to_thread(backend.focus_window, query)
                focus_err = None
            if matched is None:
                return True, False, focus_err or "focus_window_unsupported_on_host_os"
            if not matched:
                return True, False, focus_err or f"window_not_found:{query}"
            await asyncio.sleep(0.06)
            return True, True, None

        if verb == "paste":
            text = str(cmd.args.get("text", ""))
            if not text:
                return True, True, None
            if backend.is_foreground_protected():
                return True, False, "playfast_self_protected"
            copied = await asyncio.to_thread(backend.paste_text_via_clipboard, text)
            if copied is None:
                return True, False, "paste_unsupported_on_host_os"
            if not copied:
                return True, False, "clipboard_busy"
            if executor is None:
                return True, False, "executor_unavailable"
            await asyncio.sleep(0.015)
            from skydive_agent.types import ActionCommand

            snap = backend.query_desktop_state()
            paste_keys = [str(k) for k in backend.preferred_paste_hotkey(snap)]
            hk_cmd = ActionCommand(
                verb="hotkey",
                args={"keys": paste_keys},
                raw="hotkey " + "+".join(paste_keys),
            )
            res = await executor.execute(hk_cmd, getattr(bridge, "latest_frame", None))
            return True, bool(res.ok), res.error

        return False, False, None
