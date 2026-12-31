"""Plugin: Persistent Goal Supervisor (`目标模式` / `goal_set`, `goal_pause`, `goal_resume`, `goal_clear`).

Implements multi-round continuous goal supervision across step budgets, loading screens,
and user live guidance without modifying upstream `skydive_agent`.
"""
from __future__ import annotations

import asyncio
import json
import re
from typing import Any

from . import BridgePlugin, PluginManager

MSG_WS_JSON = 1


def format_goal_state_note(text: str, bridge: Any) -> str:
    if not text or "[PERSISTENT GOAL" in text or "[Playfast Goal State:" in text:
        return text
    if bridge is None:
        return text
    gtext = str(getattr(bridge, "goal_text", "") or "").strip()
    gstate = str(getattr(bridge, "goal_state", "") or "").strip()
    if not gtext:
        note = "[Playfast Goal State: 无活动目标]"
    elif gstate == "running":
        note = f"[Playfast Goal State: 进行的目标 — {gtext}]"
    elif gstate == "done":
        note = f"[Playfast Goal State: 完成的目标 — {gtext}]"
    else:
        note = f"[Playfast Goal State: 暂停的目标 — {gtext}]"
    return f"{note}\n{text}"


class GoalSupervisorPlugin(BridgePlugin):
    name = "goal_supervisor"
    wire_verbs = frozenset({"goal_set", "goal_pause", "goal_resume", "goal_clear"})

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.actions as actions_pkg
        import skydive_agent.actions.parser as parser_mod
        import skydive_agent.agent.prompts as prompts_mod
        import skydive_agent.agent.runtime as runtime_mod
        import skydive_agent.api.skydive_session as session_mod
        from skydive_agent.types import ActionCommand

        # 1. Inject `goal_*` commands & strict trigger rules into System Prompt.
        cmd_anchor = "     zoom_out           (exit zoomed close-up back to full-screen view without clicking)\n"
        if cmd_anchor not in prompts_mod._SYSTEM_PROMPT_TEMPLATE:
            cmd_anchor = "     drag X1 Y1 X2 Y2\n"
        cmd_addition = (
            "     goal_set \"TEXT\"    (activate Playfast's Persistent Goal Bar above the input capsule for continuous multi-step execution until achieved)\n"
            "     goal_pause         (pause the active persistent goal on the Goal Bar)\n"
            "     goal_resume        (resume the paused persistent goal on the Goal Bar)\n"
            "     goal_clear         (clear/delete the persistent goal and hide the Goal Bar)\n"
        )
        if "goal_set \"TEXT\"" not in prompts_mod._SYSTEM_PROMPT_TEMPLATE and cmd_anchor in prompts_mod._SYSTEM_PROMPT_TEMPLATE:
            prompts_mod._SYSTEM_PROMPT_TEMPLATE = prompts_mod._SYSTEM_PROMPT_TEMPLATE.replace(
                cmd_anchor, cmd_anchor + cmd_addition, 1
            )

        rule_anchor = 'Once the updated screenshot confirms the goal is achieved, emit `done "brief summary"` (with an optional `say "..."`).\n'
        rule_addition = (
            "   - **Playfast Persistent Goal Mode (`目标模式` / `持续目标条`, `goal_set` / `goal_pause` / `goal_resume` / `goal_clear`)**: You run inside Playfast Remote Desktop, which has a slim Persistent Goal Bar right above the bottom input capsule (opened via the `🎯` target button on the right half of the bar or via `goal_set`; hidden when no goal exists, and auto-hidden 3s after completion). **Strict trigger rule**: do NOT emit `goal_set` for ordinary one-off questions or routine commands (e.g. 'open browser', 'click confirm') — execute those directly as single tasks. ONLY emit `goal_set \"concise goal\"` when the user explicitly mentions `目标` / `目标模式` (e.g. '开启目标模式…', '定个目标…') OR explicitly asks for continuous long-running supervision ('一直…直到…', '盯紧直到…'). When asked what Goal Mode is or what the current goal is, check `[Playfast Goal State]` and answer naturally in Chinese. Use `goal_pause`, `goal_resume`, or `goal_clear` when the user asks to pause, resume, or cancel/delete the goal. While a goal is `进行的目标`, keep advancing across steps/screens; include `[GOAL_DONE]` in your final `say` or `done` ONLY when the entire goal is genuinely achieved on screen; if blocked by human verification (QR login, password, CAPTCHA), emit `say \"[GOAL_BLOCKED] <reason>\"` and stop.\n"
        )
        if "Playfast Persistent Goal Mode" not in prompts_mod._SYSTEM_PROMPT_TEMPLATE and rule_anchor in prompts_mod._SYSTEM_PROMPT_TEMPLATE:
            prompts_mod._SYSTEM_PROMPT_TEMPLATE = prompts_mod._SYSTEM_PROMPT_TEMPLATE.replace(
                rule_anchor, rule_anchor + rule_addition, 1
            )
        prompts_mod.SHARED_SYSTEM_PROMPT = prompts_mod.build_system_prompt("macos")

        # 2. Extend parser & DSML fallback with `goal_*`.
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
            if verb == "goal_pause":
                return ActionCommand(verb="goal_pause", args={}, raw=line)
            if verb == "goal_resume":
                return ActionCommand(verb="goal_resume", args={}, raw=line)
            if verb in ("goal_clear", "goal_delete", "goal_cancel"):
                return ActionCommand(verb="goal_clear", args={}, raw=line)
            if verb == "goal_set":
                gtxt = body.strip()
                if len(gtxt) >= 2 and ((gtxt[0] == '"' and gtxt[-1] == '"') or (gtxt[0] == "'" and gtxt[-1] == "'")):
                    try:
                        if gtxt[0] == '"':
                            gtxt = json.loads(gtxt)
                        else:
                            gtxt = gtxt[1:-1]
                    except Exception:
                        gtxt = gtxt[1:-1]
                gtxt = str(gtxt).strip()
                if not gtxt:
                    return ActionCommand(verb="goal_clear", args={}, raw=line)
                return ActionCommand(verb="goal_set", args={"text": gtxt}, raw=line)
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
            if v == "goal_pause":
                return "goal_pause"
            if v == "goal_resume":
                return "goal_resume"
            if v in ("goal_clear", "goal_delete", "goal_cancel"):
                return "goal_clear"
            if v == "goal_set":
                gt = (params.get("text") or params.get("goal") or "").strip()
                return f"goal_set {json.dumps(gt, ensure_ascii=False)}" if gt else "goal_clear"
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

        # 3. Extend wire translator with `goal_*`.
        orig_translate = session_mod.translate_command_to_skydive

        def _patched_translate(
            cmd: ActionCommand,
            frame: Any,
            *,
            display_id: int = 0,
            coord_space: str = "normalized",
            model_frame: Any = None,
        ) -> tuple[str | None, dict[str, Any] | None]:
            verb = cmd.verb.lower()
            if verb in ("goal_pause", "goal_resume", "goal_clear"):
                return verb, None
            if verb == "goal_set":
                gt = str(cmd.args.get("text") or "").strip()
                return (f"goal_set {json.dumps(gt, ensure_ascii=False)}" if gt else "goal_clear"), None
            return orig_translate(
                cmd,
                frame,
                display_id=display_id,
                coord_space=coord_space,
                model_frame=model_frame,
            )

        session_mod.translate_command_to_skydive = _patched_translate

    def on_bridge_init(self, bridge: Any) -> None:
        bridge.goal_text = ""
        bridge.goal_state = ""  # "" | "running" | "paused" | "done"
        bridge.goal_guidance = []
        bridge.goal_round = 0
        bridge.goal_gen = 0
        bridge.goal_done_autoclear_s = 3.0
        bridge._goal_next_task = None
        bridge._goal_autoclear_task = None
        bridge._goal_replacing_turn = False
        bridge._goal_set_in_current_turn = False
        bridge._goal_resume_after_turn = False
        bridge._goal_saw_done = False
        bridge._goal_saw_blocked = False
        bridge._goal_block_reason = ""
        bridge._goal_consecutive_errors = 0
        bridge._active_turn_display_title = ""

    def on_bridge_stop(self, bridge: Any) -> None:
        self.cancel_timers(bridge)

    @staticmethod
    def cancel_timers(bridge: Any) -> None:
        for attr in ("_goal_next_task", "_goal_autoclear_task"):
            t = getattr(bridge, attr, None)
            if t is not None and not t.done():
                t.cancel()
            setattr(bridge, attr, None)

    @staticmethod
    def emit_goal_updated(bridge: Any, *, blocked: bool = False, reason: str = "") -> None:
        bridge.writer.send_json(MSG_WS_JSON, {
            "type": "goal.updated",
            "data": {
                "text": bridge.goal_text,
                "state": bridge.goal_state if bridge.goal_text else "cleared",
                "round": bridge.goal_round,
                "blocked": blocked,
                "reason": reason,
            },
        })

    def pause_if_running(self, bridge: Any) -> None:
        if getattr(bridge, "goal_text", "") and getattr(bridge, "goal_state", "") == "running":
            bridge.goal_state = "paused"
            bridge.goal_gen += 1
            self.cancel_timers(bridge)
            self.emit_goal_updated(bridge)

    def _schedule_done_autoclear(self, bridge: Any) -> None:
        t = getattr(bridge, "_goal_autoclear_task", None)
        if t is not None and not t.done():
            t.cancel()
        expected_gen = bridge.goal_gen
        delay_s = max(0.05, float(bridge.goal_done_autoclear_s))

        async def _clear_later() -> None:
            try:
                await asyncio.sleep(delay_s)
                if bridge.stop_event.is_set() or bridge.goal_gen != expected_gen or bridge.goal_state != "done":
                    return
                bridge.goal_text = ""
                bridge.goal_state = ""
                bridge.goal_guidance.clear()
                bridge.goal_round = 0
                self.emit_goal_updated(bridge)
            except asyncio.CancelledError:
                return

        bridge._goal_autoclear_task = asyncio.create_task(_clear_later())

    @staticmethod
    def _build_goal_prompt(bridge: Any, *, is_continuation: bool, live_user_note: str = "") -> str:
        header = (
            f"[PERSISTENT GOAL CONTINUATION — Round {bridge.goal_round}]"
            if is_continuation
            else f"[PERSISTENT GOAL MODE — Round {bridge.goal_round}]"
        )
        lines = [header, f"Overall Goal: {bridge.goal_text}"]
        if bridge.goal_guidance:
            lines.append("User Guidance / Preferences:\n- " + "\n- ".join(bridge.goal_guidance))
        if live_user_note:
            lines.append(f"Immediate User Instruction: {live_user_note}")
        lines.append(
            "Execution Rules:\n"
            "1. Keep advancing step by step toward the Overall Goal across screens, matchmaking, loading, and sub-stages.\n"
            "2. Do NOT finish after a mere intermediate step; ONLY include `[GOAL_DONE]` in your final `say` or `done` "
            "when the ENTIRE Overall Goal is genuinely achieved on screen.\n"
            "3. If an unrecoverable blocker requires human action (QR code, password, CAPTCHA, account verification), "
            "explain it via `say \"[GOAL_BLOCKED] <reason>\"` and stop so the user can handle it and resume."
        )
        return "\n".join(lines)

    async def dispatch_goal_round(
        self,
        bridge: Any,
        *,
        is_continuation: bool,
        live_user_note: str = "",
    ) -> None:
        if bridge.ws is None or not bridge.goal_text or bridge.goal_state != "running":
            return
        bridge.goal_round += 1
        bridge._goal_set_in_current_turn = False
        bridge._goal_resume_after_turn = False
        bridge._goal_saw_done = False
        bridge._goal_saw_blocked = False
        bridge._goal_block_reason = ""
        if bridge.session is not None and not bridge.session.runtime.is_idle:
            bridge._goal_replacing_turn = True
        if is_continuation and bridge.session is not None:
            mem = getattr(bridge.session.runtime, "memory", None)
            if mem is not None and hasattr(mem, "prune_old_images"):
                try:
                    mem.prune_old_images(keep_recent_frames=3)
                except Exception:
                    pass
        bridge._reset_roi_state()
        await bridge.upload_fresh_baseline()
        bridge.live_event.set()
        bridge._active_turn_display_title = (
            live_user_note if live_user_note else f"🎯 {bridge.goal_text}"
        )
        prompt = self._build_goal_prompt(bridge, is_continuation=is_continuation, live_user_note=live_user_note)
        await bridge.ws.push_text(json.dumps({
            "type": "input.text.append",
            "data": {"text": prompt},
        }, ensure_ascii=False))

    def schedule_next_goal_round(self, bridge: Any, delay_s: float = 0.65) -> None:
        self.cancel_timers(bridge)
        expected_gen = bridge.goal_gen

        async def _runner() -> None:
            try:
                await asyncio.sleep(max(0.05, delay_s))
                if (
                    bridge.stop_event.is_set()
                    or bridge.goal_gen != expected_gen
                    or not bridge.goal_text
                    or bridge.goal_state != "running"
                ):
                    return
                await self.dispatch_goal_round(bridge, is_continuation=True)
            except asyncio.CancelledError:
                return

        bridge._goal_next_task = asyncio.create_task(_runner())

    def enrich_memory_turn(
        self,
        text: str,
        frame: Any,
        extra_frames: list[Any] | None,
        bridge: Any,
    ) -> str:
        return format_goal_state_note(text, bridge)

    async def on_client_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        raw_text: str,
    ) -> bool:
        if etype == "goal.set":
            gtext = str(data.get("text") or "").strip()
            active = bool(data.get("active", True))
            self.cancel_timers(bridge)
            bridge.goal_gen += 1
            if not gtext:
                was_running = bridge.goal_state == "running"
                bridge.goal_text = ""
                bridge.goal_state = ""
                bridge.goal_guidance.clear()
                bridge.goal_round = 0
                if was_running:
                    await bridge.ws.push_text(json.dumps({"type": "computer.input.nack", "data": {"scope": "user"}}))
                self.emit_goal_updated(bridge)
                return True
            if gtext != bridge.goal_text:
                bridge.goal_guidance.clear()
                bridge.goal_round = 0
            bridge.goal_text = gtext
            bridge._goal_consecutive_errors = 0
            if active:
                bridge.goal_state = "running"
                self.emit_goal_updated(bridge)
                await self.dispatch_goal_round(bridge, is_continuation=False)
            else:
                bridge.goal_state = "paused"
                self.emit_goal_updated(bridge)
            return True

        if etype == "goal.pause":
            if bridge.goal_text:
                bridge.goal_state = "paused"
                bridge.goal_gen += 1
                self.cancel_timers(bridge)
                await bridge.ws.push_text(json.dumps({"type": "computer.input.nack", "data": {"scope": "user"}}))
                self.emit_goal_updated(bridge)
            return True

        if etype == "goal.resume":
            gtext = str(data.get("text") or bridge.goal_text).strip()
            if gtext:
                bridge.goal_text = gtext
                bridge.goal_state = "running"
                bridge.goal_gen += 1
                bridge._goal_consecutive_errors = 0
                self.cancel_timers(bridge)
                self.emit_goal_updated(bridge)
                await self.dispatch_goal_round(bridge, is_continuation=(bridge.goal_round > 0))
            return True

        if etype == "goal.clear":
            was_running = bridge.goal_state == "running"
            bridge.goal_text = ""
            bridge.goal_state = ""
            bridge.goal_guidance.clear()
            bridge.goal_round = 0
            bridge.goal_gen += 1
            self.cancel_timers(bridge)
            if was_running:
                await bridge.ws.push_text(json.dumps({"type": "computer.input.nack", "data": {"scope": "user"}}))
            self.emit_goal_updated(bridge)
            return True

        if etype == "computer.input.nack":
            self.pause_if_running(bridge)
            return False  # Allow upstream session to also process nack!

        if etype == "input.text.append" and bridge.goal_text and bridge.goal_state == "running":
            user_msg = str(data.get("text") or "").strip()
            if user_msg:
                bridge.goal_guidance.append(user_msg)
                if len(bridge.goal_guidance) > 6:
                    bridge.goal_guidance = bridge.goal_guidance[-6:]
                self.cancel_timers(bridge)
                await self.dispatch_goal_round(bridge, is_continuation=True, live_user_note=user_msg)
                return True

        return False

    def on_server_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        msg: dict[str, Any],
    ) -> bool:
        if etype == "say":
            raw_say = str(data.get("text") or "")
            cleaned_say = raw_say
            if "[GOAL_BLOCKED]" in cleaned_say:
                bridge._goal_saw_blocked = True
                cleaned_say = cleaned_say.replace("[GOAL_BLOCKED]", "").strip()
                bridge._goal_block_reason = cleaned_say
            if "[GOAL_DONE]" in cleaned_say:
                bridge._goal_saw_done = True
                cleaned_say = cleaned_say.replace("[GOAL_DONE]", "").strip()
            if cleaned_say != raw_say:
                data["text"] = cleaned_say or "已完成当前目标。"
                return True
            return False

        if etype == "action.emit":
            if str(data.get("verb") or "").lower() == "done":
                summary = str((data.get("args") or {}).get("summary") or data.get("raw") or "")
                if "[GOAL_DONE]" in summary:
                    bridge._goal_saw_done = True
                if "[GOAL_BLOCKED]" in summary:
                    bridge._goal_saw_blocked = True
                    bridge._goal_block_reason = summary.replace("[GOAL_BLOCKED]", "").strip()
            return False

        if etype == "task.updated":
            title_val = str(data.get("title") or "")
            if bridge._active_turn_display_title and title_val.startswith("[PERSISTENT GOAL"):
                data["title"] = bridge._active_turn_display_title
                return True
            return False

        if etype == "task.outcome":
            bridge._active_turn_display_title = ""
            if bridge.goal_text and bridge.goal_state == "running":
                outcome = str(data.get("outcome") or "")
                if outcome in ("superseded", "cancelled"):
                    if bridge._goal_replacing_turn:
                        bridge._goal_replacing_turn = False
                    else:
                        bridge.goal_state = "paused"
                        bridge.goal_gen += 1
                        self.cancel_timers(bridge)
                        self.emit_goal_updated(bridge)
                elif bridge._goal_saw_blocked or outcome == "paused":
                    bridge.goal_state = "paused"
                    bridge.goal_gen += 1
                    self.cancel_timers(bridge)
                    self.emit_goal_updated(
                        bridge,
                        blocked=True,
                        reason=bridge._goal_block_reason or "目标执行遇到需人工处理的步骤，处理后点击 ▷ 即可继续。",
                    )
                elif outcome == "max_steps":
                    bridge._goal_consecutive_errors = 0
                    self.schedule_next_goal_round(bridge, delay_s=0.6)
                elif outcome == "error":
                    bridge._goal_consecutive_errors += 1
                    if bridge._goal_consecutive_errors < 2:
                        self.schedule_next_goal_round(bridge, delay_s=1.2)
                    else:
                        bridge.goal_state = "paused"
                        bridge.goal_gen += 1
                        self.cancel_timers(bridge)
                        self.emit_goal_updated(
                            bridge,
                            blocked=True,
                            reason="连续执行异常，目标已暂停，请检查模型连接后点击 ▷ 继续。",
                        )
                elif outcome == "completed":
                    bridge._goal_consecutive_errors = 0
                    if bridge._goal_resume_after_turn:
                        bridge._goal_resume_after_turn = False
                        self.schedule_next_goal_round(bridge, delay_s=0.35)
                    else:
                        just_created = bridge._goal_set_in_current_turn
                        bridge._goal_set_in_current_turn = False
                        last_ref = getattr(bridge.session.runtime, "_last_reflection", None) if bridge.session else None
                        ref_completed = bool(last_ref is not None and getattr(last_ref, "task_completed", False))
                        if bridge._goal_saw_done or (not just_created and ref_completed):
                            bridge.goal_state = "done"
                            bridge.goal_gen += 1
                            self.cancel_timers(bridge)
                            self.emit_goal_updated(bridge)
                            self._schedule_done_autoclear(bridge)
                        else:
                            self.schedule_next_goal_round(bridge, delay_s=0.65)
            return False

        return False

    async def on_wire_command(
        self,
        bridge: Any,
        cmd: Any,
        item: dict[str, Any],
    ) -> tuple[bool, bool, str | None]:
        if cmd.verb == "goal_set":
            gtext = str(cmd.args.get("text") or "").strip()
            self.cancel_timers(bridge)
            bridge.goal_gen += 1
            if not gtext:
                bridge.goal_text = ""
                bridge.goal_state = ""
                bridge.goal_guidance.clear()
                bridge.goal_round = 0
            else:
                if gtext != bridge.goal_text:
                    bridge.goal_guidance.clear()
                    bridge.goal_round = 1
                bridge.goal_text = gtext
                bridge.goal_state = "running"
                bridge._goal_consecutive_errors = 0
                bridge._goal_set_in_current_turn = True
            self.emit_goal_updated(bridge)
            return True, True, None

        if cmd.verb == "goal_pause":
            if bridge.goal_text:
                bridge.goal_state = "paused"
                bridge.goal_gen += 1
                self.cancel_timers(bridge)
                self.emit_goal_updated(bridge)
            return True, True, None

        if cmd.verb == "goal_resume":
            if bridge.goal_text:
                bridge.goal_state = "running"
                bridge.goal_gen += 1
                bridge._goal_consecutive_errors = 0
                self.cancel_timers(bridge)
                bridge._goal_resume_after_turn = True
                self.emit_goal_updated(bridge)
            return True, True, None

        if cmd.verb == "goal_clear":
            bridge.goal_text = ""
            bridge.goal_state = ""
            bridge.goal_guidance.clear()
            bridge.goal_round = 0
            bridge.goal_gen += 1
            self.cancel_timers(bridge)
            self.emit_goal_updated(bridge)
            return True, True, None

        return False, False, None

    def should_stream_screen(self, bridge: Any) -> bool:
        return bool(getattr(bridge, "goal_text", "") and getattr(bridge, "goal_state", "") == "running")
