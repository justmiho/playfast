"""Plugin: Runtime loop guards, step budget management, proxy env hygiene, and DSML cleanup.

Protects unmodified upstream `SkyDiveRuntime` against:
  1. Bracketed IPv6 `[::1]` entries in Windows `NO_PROXY` crashing `httpx` URL parsing.
  2. Inline DSML `string="true"` parameter attributes leaking into plain-text action lines.
  3. Premature task completion under `reflect_mode="smart"` when Step 1 only emits an
     opening `say "..."` acknowledgement without `done` or any GUI action.
  4. Silent `max_steps_per_task` exhaustion without recording a `[SYSTEM NOTICE]` in memory.
"""
from __future__ import annotations

import os
import re
from typing import Any

from . import BridgePlugin, PluginManager


def sanitize_no_proxy_env() -> None:
    """`httpx` rejects bracketed IPv6 literals like `[::1]` in `NO_PROXY` (added by Clash/system proxies)."""
    for key in ("NO_PROXY", "no_proxy"):
        val = os.environ.get(key)
        if val and "[::1]" in val:
            os.environ[key] = ",".join(p for p in (x.strip() for x in val.split(",")) if p and p != "[::1]")


class RuntimeGuardsPlugin(BridgePlugin):
    name = "runtime_guards"

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        sanitize_no_proxy_env()

        import skydive_agent.actions.parser as parser_mod
        import skydive_agent.agent.runtime as runtime_mod

        # 1. Strip stray DSML `string="true"` attributes before action parsing.
        orig_clean_line = getattr(parser_mod, "_clean_line", None)
        if callable(orig_clean_line):
            dsml_inline_attr_re = re.compile(
                r'^([A-Za-z_]+\s+)(?:(?:name|key)\s*=\s*["\'][^"\']*["\']\s+)?string\s*=\s*["\'](?:true|false)["\']\s*>\s*',
                re.IGNORECASE,
            )

            def _patched_clean_line(raw: str) -> str:
                cleaned = orig_clean_line(raw)
                if cleaned and "string=" in cleaned.lower():
                    cleaned = dsml_inline_attr_re.sub(r"\1", cleaned)
                return cleaned

            parser_mod._clean_line = _patched_clean_line

        # 2. Guard `SkyDiveRuntime._run_goal` against step-1 opening-say premature exit & silent max_steps.
        orig_run_goal = runtime_mod.SkyDiveRuntime._run_goal

        async def _patched_run_goal(self_rt: Any, goal: str, *args: Any, **kwargs: Any) -> dict[str, Any]:
            if kwargs.get("early_partial") or kwargs.get("proactive_watch"):
                return await orig_run_goal(self_rt, goal, *args, **kwargs)

            held_completed: list[tuple[tuple[Any, ...], dict[str, Any]]] = []
            orig_rt_emit = self_rt._emit

            async def _intercept_emit(ev_type: str, *e_args: Any, **e_kwargs: Any) -> None:
                if ev_type == "task.completed":
                    held_completed.append((e_args, e_kwargs))
                    return
                await orig_rt_emit(ev_type, *e_args, **e_kwargs)

            self_rt._emit = _intercept_emit
            try:
                res = await orig_run_goal(self_rt, goal, *args, **kwargs)
            finally:
                self_rt._emit = orig_rt_emit

            steps = res.get("steps") or []
            if (
                res.get("status") == "completed"
                and len(steps) == 1
                and steps[0].get("reflection") is None
                and not self_rt._cancel_event.is_set()
            ):
                acts = steps[0].get("actions") or []
                verbs = [str(a.get("verb") or "").lower() for a in acts if isinstance(a, dict)]
                if "say" in verbs and "done" not in verbs and all(v in ("say", "wait", "noop") for v in verbs):
                    held_completed.clear()
                    prev_mode = self_rt.cfg.agent.reflect_mode
                    self_rt.cfg.agent.reflect_mode = "always"
                    cont_goal = (
                        f"[SYSTEM CONTINUATION] You only spoke an acknowledgement for ({goal}) without emitting `done` "
                        "or executing any GUI action. If the user's request was purely a question and your reply already "
                        "answered it completely, emit `done`; otherwise execute the concrete GUI actions now."
                    )
                    try:
                        res = await orig_run_goal(self_rt, cont_goal, *args, **kwargs)
                    finally:
                        self_rt.cfg.agent.reflect_mode = prev_mode
                    if res.get("status") == "max_steps":
                        self_rt.memory.append_user(
                            f"[SYSTEM NOTICE] Task paused automatically after reaching max_steps_per_task "
                            f"({res.get('total_steps')}/{self_rt.cfg.agent.max_steps_per_task}) before completion. "
                            "Do NOT claim you are still running; when the user replies, resume from the current screen state."
                        )
                    return res

            if res.get("status") == "max_steps":
                self_rt.memory.append_user(
                    f"[SYSTEM NOTICE] Task paused automatically after reaching max_steps_per_task "
                    f"({res.get('total_steps')}/{self_rt.cfg.agent.max_steps_per_task}) before completion. "
                    "Do NOT claim you are still running; when the user replies, resume from the current screen state."
                )

            for e_args, e_kwargs in held_completed:
                await orig_rt_emit("task.completed", *e_args, **e_kwargs)
            return res

        runtime_mod.SkyDiveRuntime._run_goal = _patched_run_goal

    def on_bridge_init(self, bridge: Any) -> None:
        sanitize_no_proxy_env()
        if not hasattr(bridge, "max_steps_per_task"):
            bridge.max_steps_per_task = 160

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        raw_steps = pf_cfg.get("max_steps_per_task")
        if isinstance(raw_steps, int) and not isinstance(raw_steps, bool):
            bridge.max_steps_per_task = max(10, min(1000, int(raw_steps)))
            if bridge.app is not None:
                rt = bridge.app.state.runtime
                sessions = bridge.app.state.sessions
                all_rts = [rt, *sessions._sessions.values(), *(s.runtime for s in sessions._app_sessions.values())]
                for r in all_rts:
                    r.cfg.agent.max_steps_per_task = bridge.max_steps_per_task
            if bridge.session is not None:
                bridge.session.runtime.cfg.agent.max_steps_per_task = bridge.max_steps_per_task

    def export_config(self, bridge: Any) -> dict[str, Any]:
        return {"max_steps_per_task": int(getattr(bridge, "max_steps_per_task", 160))}
