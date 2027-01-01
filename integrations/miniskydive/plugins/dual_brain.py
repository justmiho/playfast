"""Plugin: Heterogeneous Fast/Slow Dual-Brain LLM Router (`DualBrainPlugin`).

Strictly OS-agnostic (`docs/miniskydive-upstream-sync.md` §一.2): routes high-frequency
no-CoT `stream_fast_action` calls to the primary Fast Brain model while routing
post-burst / 3-strike `reflect_low_thinking` & `verify_reflection` calls to an
independently configurable Slow Reflector model (with configurable reasoning effort:
`"low"` | `"medium"` | `"high"` | `"disabled"`).

Key invariants:
  1. **100% Append-Only Prefix KV-Cache Hit on Both Endpoints**:
     Because upstream `SharedKVCacheMemory32K` is strictly append-only, both the Fast
     endpoint and the Slow endpoint maintain uninterrupted prefix cache hits across
     their own turns, with isolated `_uploaded_img_keys` dedup tracking.
  2. **Unified Pixel Coordinate Space**:
     Enforces a single shared `coord_space` (`"pixel"` on desktop hosts) across Fast
     and Slow brains so coordinates written in `next_action_plan` never drift.
  3. **Realtime / Gemini Live Auto-Collapse & Zero Secret Leakage**:
     Automatically bypasses separate Slow Brain routing when the primary brain uses
     full-duplex `openai_realtime` or `gemini_live`, and wipes all slow-brain API keys
     from memory immediately upon session disconnect.
"""
from __future__ import annotations

import copy
import time
import uuid
from typing import Any, AsyncIterator

from . import BridgePlugin, PluginManager

_VALID_REASONING_EFFORTS = frozenset({"low", "medium", "high", "disabled"})


def normalize_slow_reasoning_effort(raw: Any) -> str:
    val = str(raw or "").strip().lower()
    if val in ("off", "none", "disable", "disabled", "false"):
        return "disabled"
    if val in ("med", "medium"):
        return "medium"
    if val == "high":
        return "high"
    return "low"


class DualBrainRouterLLM:
    """Transparent `DualModeLLM` router delegating Fast streaming and Slow reflection independently."""

    def __init__(
        self,
        fast_llm: Any,
        *,
        slow_llm: Any = None,
        slow_enabled: bool = False,
        slow_reasoning_effort: str = "low",
    ) -> None:
        self.fast_llm = fast_llm
        self.slow_llm = slow_llm
        self.slow_enabled = bool(slow_enabled)
        self.slow_reasoning_effort = normalize_slow_reasoning_effort(slow_reasoning_effort)
        self.last_usage: dict[str, Any] = {}
        self.last_ttft_ms: float | None = None

    @property
    def cfg(self) -> Any:
        return self.fast_llm.cfg

    @property
    def session_id(self) -> str:
        return getattr(self.fast_llm, "session_id", "default")

    @property
    def _dedup_checked(self) -> bool:
        return bool(getattr(self.fast_llm, "_dedup_checked", False))

    @_dedup_checked.setter
    def _dedup_checked(self, val: bool) -> None:
        if hasattr(self.fast_llm, "_dedup_checked"):
            self.fast_llm._dedup_checked = val

    @property
    def _dedup_enabled(self) -> bool:
        return bool(getattr(self.fast_llm, "_dedup_enabled", False))

    @_dedup_enabled.setter
    def _dedup_enabled(self, val: bool) -> None:
        if hasattr(self.fast_llm, "_dedup_enabled"):
            self.fast_llm._dedup_enabled = val

    @property
    def _uploaded_img_keys(self) -> set[str]:
        keys = getattr(self.fast_llm, "_uploaded_img_keys", None)
        return keys if isinstance(keys, set) else set()

    def _is_primary_realtime(self) -> bool:
        try:
            from skydive_agent.llm.realtime_bridge import resolve_realtime_provider

            return resolve_realtime_provider(self.fast_llm.cfg) is not None
        except Exception:
            d = str(getattr(self.fast_llm.cfg, "dialect", "") or "").strip().lower()
            return d in ("openai_realtime", "gemini_live")

    def active_slow_client(self) -> Any:
        """Return the active Slow Brain LLM client (falls back to Fast Brain when disabled or Realtime)."""
        effort = normalize_slow_reasoning_effort(self.slow_reasoning_effort)
        if hasattr(self.fast_llm, "cfg") and hasattr(self.fast_llm.cfg, "reflect_reasoning_effort"):
            self.fast_llm.cfg.reflect_reasoning_effort = "none" if effort == "disabled" else effort

        if (
            self.slow_enabled
            and self.slow_llm is not None
            and not self._is_primary_realtime()
            and str(getattr(getattr(self.slow_llm, "cfg", None), "model", "") or "").strip()
        ):
            if hasattr(self.slow_llm, "cfg") and hasattr(self.slow_llm.cfg, "reflect_reasoning_effort"):
                self.slow_llm.cfg.reflect_reasoning_effort = "none" if effort == "disabled" else effort
            return self.slow_llm
        return self.fast_llm

    def for_session(self, session_id: str) -> "DualBrainRouterLLM":
        fast_child = (
            self.fast_llm.for_session(session_id)
            if hasattr(self.fast_llm, "for_session")
            else self.fast_llm
        )
        slow_child = (
            self.slow_llm.for_session(session_id)
            if (self.slow_llm is not None and hasattr(self.slow_llm, "for_session"))
            else self.slow_llm
        )
        return DualBrainRouterLLM(
            fast_child,
            slow_llm=slow_child,
            slow_enabled=self.slow_enabled,
            slow_reasoning_effort=self.slow_reasoning_effort,
        )

    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
        self.last_usage = {}
        self.last_ttft_ms = None
        async for chunk in self.fast_llm.stream_fast_action(messages):
            self.last_ttft_ms = getattr(self.fast_llm, "last_ttft_ms", None)
            yield chunk
        self.last_usage = dict(getattr(self.fast_llm, "last_usage", {}) or {})
        self.last_ttft_ms = getattr(self.fast_llm, "last_ttft_ms", None)

    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> Any:
        client = self.active_slow_client()
        return await client.reflect_low_thinking(messages)

    async def verify_reflection(self, messages: list[dict[str, Any]]) -> Any:
        client = self.active_slow_client()
        fn = getattr(client, "verify_reflection", client.reflect_low_thinking)
        return await fn(messages)

    async def prefill_cache(self, messages: list[dict[str, Any]]) -> float:
        import asyncio

        tasks: list[Any] = []
        if hasattr(self.fast_llm, "prefill_cache"):
            tasks.append(self.fast_llm.prefill_cache(messages))
        slow_c = self.active_slow_client()
        if slow_c is not self.fast_llm and hasattr(slow_c, "prefill_cache"):
            tasks.append(slow_c.prefill_cache(messages))
        if not tasks:
            return 0.0
        results = await asyncio.gather(*tasks, return_exceptions=True)
        elapsed_vals = [float(r) for r in results if isinstance(r, (int, float)) and not isinstance(r, bool)]
        return max(elapsed_vals) if elapsed_vals else 0.0

    async def detect_max_model_len(self) -> int | None:
        import asyncio

        tasks: list[Any] = []
        if hasattr(self.fast_llm, "detect_max_model_len"):
            tasks.append(self.fast_llm.detect_max_model_len())
        slow_c = self.active_slow_client()
        if slow_c is not self.fast_llm and hasattr(slow_c, "detect_max_model_len"):
            tasks.append(slow_c.detect_max_model_len())
        if not tasks:
            return None
        results = await asyncio.gather(*tasks, return_exceptions=True)
        valid = [int(r) for r in results if isinstance(r, int) and not isinstance(r, bool) and r > 0]
        return min(valid) if valid else None

    async def release_remote_session(self) -> None:
        clients = [self.fast_llm]
        if self.slow_llm is not None and self.slow_llm is not self.fast_llm:
            clients.append(self.slow_llm)
        for client in clients:
            fn = getattr(client, "release_remote_session", None)
            if callable(fn):
                try:
                    await fn()
                except Exception:
                    pass

    def __getattr__(self, item: str) -> Any:
        # Forward only real attributes on `fast_llm` so `hasattr` semantics stay truthful.
        fast = self.__dict__.get("fast_llm")
        if fast is not None and hasattr(fast, item):
            return getattr(fast, item)
        raise AttributeError(f"'{type(self).__name__}' object has no attribute {item!r}")

    def clear_secrets(self) -> None:
        for client in (self.fast_llm, self.slow_llm):
            cfg_obj = getattr(client, "cfg", None)
            if cfg_obj is not None:
                cfg_obj.api_key_value = ""
                cfg_obj.api_key_cleared = True

    async def aclose(self) -> None:
        if self.slow_llm is not None and self.slow_llm is not self.fast_llm:
            try:
                await self.slow_llm.aclose()
            except Exception:
                pass
        await self.fast_llm.aclose()

    async def call_lightweight_json(
        self,
        messages: list[dict[str, Any]],
        *,
        session_suffix: str = "playbook",
        reasoning_effort: str = "disabled",
    ) -> Any:
        return await invoke_isolated_json_llm(
            self,
            messages,
            session_suffix=session_suffix,
            reasoning_effort=reasoning_effort,
        )


async def _call_direct_isolated_json(
    iso_client: Any,
    messages: list[dict[str, Any]],
    *,
    effort: str,
) -> Any:
    """Direct isolated JSON request for real `UnifiedDualModeLLM` clients (avoids reflector-specific rescue)."""
    from skydive_agent.llm.client import LLMCallResult, _is_temperature_rejection, _with_rescue_instruction

    use_fast = (effort == "disabled") and not (
        callable(getattr(iso_client, "_is_kimi_endpoint", None)) and iso_client._is_kimi_endpoint()
    )
    if use_fast:
        payload = iso_client.build_fast_action_payload(messages)
        payload["stream"] = False
        payload.pop("stream_options", None)
        payload["max_tokens"] = 1024
    else:
        payload = iso_client.build_low_reflect_payload(messages)
        payload["stream"] = False
        payload.pop("stream_options", None)
        payload["max_tokens"] = max(2048, int(payload.get("max_tokens") or 0))
    payload["response_format"] = {"type": "json_object"}
    if getattr(iso_client, "_omit_temperature", False):
        payload.pop("temperature", None)

    t0 = time.perf_counter()
    endpoint = iso_client._endpoint()
    headers = iso_client._headers()
    client = iso_client._client

    resp = await client.post(endpoint, headers=headers, json=payload)
    if "temperature" in payload and _is_temperature_rejection(resp.status_code, resp.text[:300]):
        payload.pop("temperature", None)
        resp = await client.post(endpoint, headers=headers, json=payload)
    if resp.status_code == 400 and "response_format" in payload and "response_format" in (resp.text or "").lower():
        payload.pop("response_format", None)
        resp = await client.post(endpoint, headers=headers, json=payload)
    if resp.status_code >= 400:
        raise RuntimeError(f"Playbook JSON LLM HTTP {resp.status_code}: {resp.text[:300]}")

    data = resp.json()
    usage = data.get("usage") if isinstance(data.get("usage"), dict) else {}
    choices = data.get("choices") or []
    msg = choices[0].get("message") if choices else {}
    content = (msg.get("content") or "").strip() if isinstance(msg, dict) else ""
    reasoning = (msg.get("reasoning_content") or msg.get("reasoning") or "").strip() if isinstance(msg, dict) else ""

    if not content and reasoning:
        rescue_instruction = (
            f"[Completed reasoning excerpt]\n{reasoning[-2000:]}\n\n"
            "Output ONLY the final strict JSON object requested by the user prompt."
        )
        rescue_msgs = _with_rescue_instruction(messages, rescue_instruction)
        rescue_payload = iso_client.build_fast_action_payload(rescue_msgs)
        rescue_payload["stream"] = False
        rescue_payload.pop("stream_options", None)
        rescue_payload["max_tokens"] = 512
        rescue_payload["response_format"] = {"type": "json_object"}
        if getattr(iso_client, "_omit_temperature", False):
            rescue_payload.pop("temperature", None)
        r2 = await client.post(endpoint, headers=headers, json=rescue_payload)
        if r2.status_code == 400 and "response_format" in (r2.text or "").lower():
            rescue_payload.pop("response_format", None)
            r2 = await client.post(endpoint, headers=headers, json=rescue_payload)
        if r2.status_code < 400:
            c2 = r2.json().get("choices") or []
            m2 = c2[0].get("message") if c2 else {}
            content = (m2.get("content") or "").strip() if isinstance(m2, dict) else ""

    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    return LLMCallResult(
        content=content,
        reasoning_content=reasoning,
        elapsed_ms=elapsed_ms,
        usage=usage,
    )


async def invoke_isolated_json_llm(
    llm: Any,
    messages: list[dict[str, Any]],
    *,
    session_suffix: str = "playbook",
    reasoning_effort: str = "disabled",
) -> Any:
    """Invoke a lightweight JSON-only LLM request on an isolated session without mutating `target.cfg`."""
    target = llm.active_slow_client() if isinstance(llm, DualBrainRouterLLM) else llm
    if target is None:
        return None
    has_direct = (
        callable(getattr(target, "build_fast_action_payload", None))
        and callable(getattr(target, "build_low_reflect_payload", None))
        and callable(getattr(target, "_endpoint", None))
        and callable(getattr(target, "_headers", None))
        and getattr(target, "_client", None) is not None
    )
    if not has_direct and not callable(getattr(target, "reflect_low_thinking", None)):
        return None
    if callable(getattr(target, "for_session", None)) and hasattr(target, "cfg") and target.cfg is not None:
        orig_cfg = target.cfg
        iso_cfg = copy.copy(orig_cfg)
        eff = normalize_slow_reasoning_effort(reasoning_effort)
        if callable(getattr(target, "_is_kimi_endpoint", None)) and target._is_kimi_endpoint() and eff == "disabled":
            eff = "low"
        iso_cfg.reflect_reasoning_effort = "none" if eff == "disabled" else eff
        max_tok = 2048 if eff != "disabled" else 1024
        cur_max = getattr(iso_cfg, "reflect_max_tokens", max_tok)
        iso_cfg.reflect_max_tokens = max(int(cur_max) if cur_max else 0, max_tok) if eff != "disabled" else min(
            int(cur_max) if cur_max else max_tok, max_tok
        )
        iso_client = target.for_session(f"pb_{session_suffix}_{uuid.uuid4().hex[:8]}")
        iso_client.cfg = iso_cfg
        try:
            if has_direct:
                return await _call_direct_isolated_json(iso_client, messages, effort=eff)
            return await iso_client.reflect_low_thinking(messages)
        finally:
            if iso_client is target:
                target.cfg = orig_cfg
    if has_direct:
        eff = normalize_slow_reasoning_effort(reasoning_effort)
        return await _call_direct_isolated_json(target, messages, effort=eff)
    return await target.reflect_low_thinking(messages)


def _iter_bridge_runtimes(bridge: Any) -> list[Any]:
    out: list[Any] = []
    seen: set[int] = set()
    app = getattr(bridge, "app", None)
    if app is not None and getattr(app, "state", None) is not None:
        base_rt = getattr(app.state, "runtime", None)
        if base_rt is not None and id(base_rt) not in seen:
            seen.add(id(base_rt))
            out.append(base_rt)
        sessions = getattr(app.state, "sessions", None)
        if sessions is not None:
            for r in list(getattr(sessions, "_sessions", {}).values()):
                if r is not None and id(r) not in seen:
                    seen.add(id(r))
                    out.append(r)
            for s in list(getattr(sessions, "_app_sessions", {}).values()):
                r = getattr(s, "runtime", None)
                if r is not None and id(r) not in seen:
                    seen.add(id(r))
                    out.append(r)
    sess = getattr(bridge, "session", None)
    if sess is not None and getattr(sess, "runtime", None) is not None:
        if id(sess.runtime) not in seen:
            seen.add(id(sess.runtime))
            out.append(sess.runtime)
    return out


class DualBrainPlugin(BridgePlugin):
    """Mounts `DualBrainRouterLLM` onto `SkyDiveRuntime` and syncs slow-brain `/v1/config` settings."""

    name = "dual_brain"

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.llm.client as client_mod

        orig_build_low_reflect = client_mod.UnifiedDualModeLLM.build_low_reflect_payload

        def _patched_build_low_reflect_payload(self_llm: Any, messages: list[dict[str, Any]]) -> dict[str, Any]:
            payload = orig_build_low_reflect(self_llm, messages)
            eff = str(getattr(getattr(self_llm, "cfg", None), "reflect_reasoning_effort", "") or "").strip().lower()
            if eff in ("none", "disabled"):
                if isinstance(payload.get("chat_template_kwargs"), dict):
                    tk = dict(payload["chat_template_kwargs"])
                    tk["enable_thinking"] = False
                    tk.pop("reasoning_effort", None)
                    if str(getattr(self_llm.cfg, "dialect", "") or "").strip().lower() == "deepseek":
                        tk["thinking_mode"] = "chat"
                    payload["chat_template_kwargs"] = tk
                if "reasoning_effort" in payload and not self_llm._is_kimi_endpoint():
                    payload.pop("reasoning_effort", None)
            return payload

        client_mod.UnifiedDualModeLLM.build_low_reflect_payload = _patched_build_low_reflect_payload

    def on_bridge_init(self, bridge: Any) -> None:
        bridge.slow_llm_enabled = False
        bridge.slow_llm_url = ""
        bridge.slow_llm_model = ""
        bridge.slow_llm_dialect = ""
        bridge._slow_llm_api_key = ""
        bridge.slow_llm_key_inherited = True
        bridge.slow_reasoning_effort = "low"

    def on_bridge_session_ready(self, bridge: Any, session: Any) -> None:
        if not getattr(bridge, "slow_llm_enabled", False):
            bridge._slow_llm_api_key = ""
            bridge.slow_llm_url = ""
            bridge.slow_llm_model = ""
            bridge.slow_llm_dialect = ""
            bridge.slow_llm_key_inherited = True

        self._sync_bridge_runtimes(bridge)

    def on_bridge_stop(self, bridge: Any) -> None:
        bridge._slow_llm_api_key = ""
        for rt in _iter_bridge_runtimes(bridge):
            if isinstance(getattr(rt, "llm", None), DualBrainRouterLLM):
                rt.llm.clear_secrets()
            if isinstance(getattr(getattr(rt, "reflector", None), "llm", None), DualBrainRouterLLM):
                rt.reflector.llm.clear_secrets()

    def _sync_bridge_runtimes(self, bridge: Any) -> None:
        from skydive_agent.config import sanitize_api_token, sanitize_ascii_field
        from skydive_agent.llm.client import UnifiedDualModeLLM
        from skydive_agent.llm.realtime_bridge import resolve_realtime_provider

        effort = normalize_slow_reasoning_effort(getattr(bridge, "slow_reasoning_effort", "low"))
        slow_on = bool(getattr(bridge, "slow_llm_enabled", False))
        cfg_slow_url = sanitize_ascii_field(getattr(bridge, "slow_llm_url", "")).rstrip("/")
        cfg_slow_model = sanitize_ascii_field(getattr(bridge, "slow_llm_model", ""))
        cfg_slow_dialect = sanitize_ascii_field(getattr(bridge, "slow_llm_dialect", "")).strip().lower()
        cfg_slow_key = sanitize_api_token(getattr(bridge, "_slow_llm_api_key", ""))
        key_inherited = bool(getattr(bridge, "slow_llm_key_inherited", True))

        for rt in _iter_bridge_runtimes(bridge):
            # Enforce unified pixel coordinate space on desktop targets so Fast & Slow plans never drift.
            if getattr(getattr(rt, "cfg", None), "agent", None) is not None:
                if str(rt.cfg.agent.device_target or "").lower() not in ("android", "phone"):
                    rt.cfg.agent.coord_space = "pixel"

            raw_llm = rt.llm.fast_llm if isinstance(rt.llm, DualBrainRouterLLM) else rt.llm
            if raw_llm is None:
                continue

            is_rt_mode = False
            if hasattr(raw_llm, "cfg"):
                try:
                    is_rt_mode = resolve_realtime_provider(raw_llm.cfg) is not None
                except Exception:
                    is_rt_mode = False

            eff_slow_on = bool(slow_on and not is_rt_mode and (cfg_slow_model or cfg_slow_url))
            slow_client = None

            if eff_slow_on and hasattr(raw_llm, "cfg"):
                slow_cfg = copy.deepcopy(raw_llm.cfg)
                primary_dialect = sanitize_ascii_field(getattr(raw_llm.cfg, "dialect", "")).strip().lower()
                if cfg_slow_dialect:
                    slow_cfg.dialect = cfg_slow_dialect
                elif primary_dialect and primary_dialect not in ("openai_realtime", "gemini_live"):
                    slow_cfg.dialect = primary_dialect
                else:
                    slow_cfg.dialect = "openai"
                eff_url = cfg_slow_url or sanitize_ascii_field(raw_llm.cfg.base_url).rstrip("/")
                eff_model = cfg_slow_model or sanitize_ascii_field(raw_llm.cfg.model)
                slow_cfg.base_url = eff_url
                slow_cfg.model = eff_model
                slow_cfg.reflect_reasoning_effort = "none" if effort == "disabled" else effort
                if not key_inherited:
                    slow_cfg.api_key_value = cfg_slow_key
                    slow_cfg.api_key_cleared = cfg_slow_key == ""
                elif cfg_slow_key:
                    slow_cfg.api_key_value = cfg_slow_key
                    slow_cfg.api_key_cleared = False
                else:
                    # Inherit primary Fast Brain key only when sharing the exact same endpoint URL.
                    same_url = eff_url.rstrip("/").lower() == sanitize_ascii_field(raw_llm.cfg.base_url).rstrip("/").lower()
                    if same_url:
                        slow_cfg.api_key_value = raw_llm.cfg.api_key_value
                        slow_cfg.api_key_cleared = raw_llm.cfg.api_key_cleared
                    else:
                        slow_cfg.api_key_value = ""
                        slow_cfg.api_key_cleared = True

                existing_slow = rt.llm.slow_llm if isinstance(rt.llm, DualBrainRouterLLM) else None
                if (
                    isinstance(existing_slow, UnifiedDualModeLLM)
                    and existing_slow is not raw_llm
                    and existing_slow.cfg.base_url == slow_cfg.base_url
                    and existing_slow.cfg.model == slow_cfg.model
                ):
                    existing_slow.cfg.dialect = slow_cfg.dialect
                    existing_slow.cfg.api_key_value = slow_cfg.api_key_value
                    existing_slow.cfg.api_key_cleared = slow_cfg.api_key_cleared
                    existing_slow.cfg.reflect_reasoning_effort = slow_cfg.reflect_reasoning_effort
                    slow_client = existing_slow
                else:
                    shared_http = getattr(raw_llm, "_client", None)
                    sid = getattr(raw_llm, "session_id", None)
                    slow_client = UnifiedDualModeLLM(slow_cfg, http_client=shared_http, session_id=sid)

            prev_slow = rt.llm.slow_llm if isinstance(rt.llm, DualBrainRouterLLM) else None
            if prev_slow is not None and prev_slow is not raw_llm and prev_slow is not slow_client:
                if getattr(prev_slow, "cfg", None) is not None:
                    prev_slow.cfg.api_key_value = ""
                    prev_slow.cfg.api_key_cleared = True
                prev_http = getattr(prev_slow, "_client", None)
                fast_http = getattr(raw_llm, "_client", None)
                if prev_http is not None and prev_http is not fast_http and hasattr(prev_slow, "aclose"):
                    try:
                        import asyncio

                        asyncio.get_running_loop().create_task(prev_slow.aclose())
                    except RuntimeError:
                        pass

            if isinstance(rt.llm, DualBrainRouterLLM):
                rt.llm.fast_llm = raw_llm
                rt.llm.slow_llm = slow_client
                rt.llm.slow_enabled = eff_slow_on
                rt.llm.slow_reasoning_effort = effort
                router = rt.llm
            else:
                router = DualBrainRouterLLM(
                    raw_llm,
                    slow_llm=slow_client,
                    slow_enabled=eff_slow_on,
                    slow_reasoning_effort=effort,
                )
                rt.llm = router

            if getattr(rt, "reflector", None) is not None:
                rt.reflector.llm = router

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        from skydive_agent.config import sanitize_api_token, sanitize_ascii_field

        slow_obj = pf_cfg.get("slow_llm") if isinstance(pf_cfg.get("slow_llm"), dict) else {}

        if "enabled" in slow_obj or "slow_enabled" in pf_cfg:
            raw_en = slow_obj.get("enabled", pf_cfg.get("slow_enabled", False))
            if isinstance(raw_en, bool):
                bridge.slow_llm_enabled = raw_en

        if "url" in slow_obj or "slow_url" in pf_cfg:
            raw_u = slow_obj.get("url", pf_cfg.get("slow_url", ""))
            if isinstance(raw_u, str):
                bridge.slow_llm_url = sanitize_ascii_field(raw_u).rstrip("/")

        if "model" in slow_obj or "slow_model" in pf_cfg:
            raw_m = slow_obj.get("model", pf_cfg.get("slow_model", ""))
            if isinstance(raw_m, str):
                bridge.slow_llm_model = sanitize_ascii_field(raw_m)

        if "dialect" in slow_obj or "slow_dialect" in pf_cfg:
            raw_d = slow_obj.get("dialect", pf_cfg.get("slow_dialect", ""))
            if isinstance(raw_d, str):
                bridge.slow_llm_dialect = sanitize_ascii_field(raw_d).strip().lower()

        if "reasoning_effort" in slow_obj or "slow_reasoning_effort" in pf_cfg:
            raw_eff = slow_obj.get("reasoning_effort", pf_cfg.get("slow_reasoning_effort", "low"))
            bridge.slow_reasoning_effort = normalize_slow_reasoning_effort(raw_eff)

        if "inherit_key" in slow_obj or "slow_inherit_key" in pf_cfg:
            raw_inh = slow_obj.get("inherit_key", pf_cfg.get("slow_inherit_key", True))
            if isinstance(raw_inh, bool):
                bridge.slow_llm_key_inherited = raw_inh

        for tok_key in ("token", "api_key"):
            if tok_key in slow_obj and isinstance(slow_obj[tok_key], str):
                bridge._slow_llm_api_key = sanitize_api_token(slow_obj[tok_key])
                if "inherit_key" not in slow_obj:
                    bridge.slow_llm_key_inherited = False
                break
        else:
            if "slow_token" in pf_cfg and isinstance(pf_cfg["slow_token"], str):
                bridge._slow_llm_api_key = sanitize_api_token(pf_cfg["slow_token"])
                if "slow_inherit_key" not in pf_cfg:
                    bridge.slow_llm_key_inherited = False

        if not getattr(bridge, "slow_llm_enabled", False):
            bridge._slow_llm_api_key = ""
            bridge.slow_llm_url = ""
            bridge.slow_llm_model = ""
            bridge.slow_llm_dialect = ""
            bridge.slow_llm_key_inherited = True

        self._sync_bridge_runtimes(bridge)

    def export_config(self, bridge: Any) -> dict[str, Any]:
        return {
            "slow_llm": {
                "enabled": bool(getattr(bridge, "slow_llm_enabled", False)),
                "url": str(getattr(bridge, "slow_llm_url", "") or ""),
                "model": str(getattr(bridge, "slow_llm_model", "") or ""),
                "dialect": str(getattr(bridge, "slow_llm_dialect", "") or ""),
                "has_api_key": bool(getattr(bridge, "_slow_llm_api_key", "")),
                "inherit_key": bool(getattr(bridge, "slow_llm_key_inherited", True)),
                "reasoning_effort": normalize_slow_reasoning_effort(
                    getattr(bridge, "slow_reasoning_effort", "low")
                ),
            }
        }
