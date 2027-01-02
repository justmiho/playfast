"""Plugin: Symmetrical Two-Slot Multi-Protocol & Thinking-Dialect LLM Router (`DualBrainPlugin`).

Strictly OS-agnostic (`docs/miniskydive-upstream-sync.md` §一.2): treats the Fast (Action)
slot and Slow (Planning / Reflection) slot as two symmetrical, independently configurable
model & reasoning-effort slots backed by `llm_dialect.py` (`openai_completions`,
`openai_responses`, `anthropic_messages`, and vendor-specific thinking dialects).

Key invariants:
  1. **100% Append-Only Prefix KV-Cache Hit on Both Slots**:
     Because upstream `SharedKVCacheMemory32K` is strictly append-only, both slots
     maintain uninterrupted prefix cache hits across turns, with isolated `_uploaded_img_keys`
     dedup tracking when pointing to distinct endpoints.
  2. **Unified Pixel Coordinate Space**:
     Enforces a single shared `coord_space` (`"pixel"` on desktop hosts) across both slots
     so coordinates written in `next_action_plan` never drift.
  3. **Realtime / Gemini Live Auto-Collapse & Zero Secret Leakage**:
     Automatically bypasses separate Slow slot routing when the Fast slot uses full-duplex
     `openai_realtime` or `gemini_live`, and wipes all API keys from memory upon disconnect.
"""
from __future__ import annotations

import copy
import json
import time
import uuid
from typing import Any, AsyncIterator

import httpx

from . import BridgePlugin, PluginManager
from .llm_dialect import (
    CANONICAL_REASONING_EFFORTS,
    ModelThinkingSpec,
    build_slot_payload,
    build_wire_headers,
    classify_recoverable_400,
    extract_stream_sse_delta,
    infer_model_thinking_spec,
    normalize_fast_reasoning_effort,
    normalize_protocol,
    normalize_reasoning_effort,
    normalize_slow_reasoning_effort,
    normalize_thinking_format,
    normalize_usage_dict,
    parse_non_stream_response,
    resolve_wire_endpoint,
)
from .runtime_guards import (
    _ContextOverflowGuardLLMProxy,
    detect_strict_endpoint_max_model_len,
    reconcile_runtime_context_window,
    unwrap_llm_proxy,
)

def _reset_slot_adaptive_state_if_changed(slot_llm: Any) -> None:
    if slot_llm is None:
        return
    cfg_obj = getattr(slot_llm, "cfg", None)
    if cfg_obj is None:
        return
    sig = (
        str(getattr(cfg_obj, "base_url", "") or "").strip().rstrip("/"),
        str(getattr(cfg_obj, "model", "") or "").strip(),
        str(getattr(cfg_obj, "pf_protocol", "") or getattr(cfg_obj, "dialect", "") or "").strip().lower(),
        str(getattr(cfg_obj, "pf_thinking_format", "auto") or "auto").strip().lower(),
    )
    prev_sig = getattr(slot_llm, "_pf_slot_adaptive_sig", None)
    if prev_sig is not None and prev_sig != sig:
        slot_llm._pf_adaptive_state = {
            "forced_min_effort": "",
            "stripped_params": set(),
            "force_max_completion_tokens": False,
        }
        slot_llm._omit_temperature = False
        slot_llm._fallback_active = False
    slot_llm._pf_slot_adaptive_sig = sig

_VALID_REASONING_EFFORTS = frozenset(CANONICAL_REASONING_EFFORTS)


def _effort_to_cfg_reflect_field(effort: str) -> str:
    norm = normalize_slow_reasoning_effort(effort)
    return "none" if norm == "disabled" else norm


def _cfg_reflect_field_to_effort(raw: Any) -> str:
    return normalize_slow_reasoning_effort(raw)


def _resolve_llm_spec(llm_obj: Any) -> ModelThinkingSpec:
    cfg = getattr(llm_obj, "cfg", None)
    model = str(getattr(cfg, "model", "") or "")
    base_url = str(getattr(cfg, "base_url", "") or "")
    raw_dialect = str(getattr(cfg, "dialect", "") or "deepseek")
    proto = str(getattr(cfg, "pf_protocol", "") or raw_dialect)
    tf = str(getattr(cfg, "pf_thinking_format", "auto") or "auto")
    return infer_model_thinking_spec(
        model,
        base_url,
        protocol=proto,
        thinking_format=tf,
        raw_dialect_hint=raw_dialect,
    )


def _get_adaptive_state(llm_obj: Any) -> dict[str, Any]:
    state = getattr(llm_obj, "_pf_adaptive_state", None)
    if not isinstance(state, dict):
        state = {
            "forced_min_effort": "",
            "stripped_params": set(),
            "force_max_completion_tokens": False,
        }
        try:
            setattr(llm_obj, "_pf_adaptive_state", state)
        except Exception:
            pass
    return state


def _apply_400_recovery(llm_obj: Any, action: str, detail: str) -> bool:
    st = _get_adaptive_state(llm_obj)
    if action == "force_min_thinking":
        if st["forced_min_effort"] == detail:
            return False
        st["forced_min_effort"] = detail
        return True
    if action == "use_max_completion_tokens":
        if st["force_max_completion_tokens"]:
            return False
        st["force_max_completion_tokens"] = True
        return True
    if action == "strip_param":
        stripped: set[str] = st["stripped_params"]
        if detail in stripped:
            return False
        stripped.add(detail)
        return True
    return False


class DualBrainRouterLLM:
    """Transparent `DualModeLLM` router delegating Fast (Action) and Slow (Planning) slots independently."""

    def __init__(
        self,
        fast_llm: Any,
        *,
        slow_llm: Any = None,
        slow_enabled: bool = False,
        fast_reasoning_effort: str = "disabled",
        slow_reasoning_effort: str = "low",
    ) -> None:
        self.fast_llm = fast_llm
        self.slow_llm = slow_llm
        self.slow_enabled = bool(slow_enabled)
        self.fast_reasoning_effort = normalize_fast_reasoning_effort(fast_reasoning_effort)
        self.slow_reasoning_effort = normalize_slow_reasoning_effort(slow_reasoning_effort)
        self.last_usage: dict[str, Any] = {}
        self.last_ttft_ms: float | None = None
        self._sync_fast_cfg_effort()

    def _sync_fast_cfg_effort(self) -> None:
        eff = normalize_fast_reasoning_effort(self.fast_reasoning_effort)
        if hasattr(self.fast_llm, "cfg") and self.fast_llm.cfg is not None:
            try:
                self.fast_llm.cfg.pf_fast_effort = eff
            except Exception:
                pass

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
        """Return the active Slow Slot LLM client (falls back to Fast Slot model when sharing model or Realtime)."""
        effort = normalize_slow_reasoning_effort(self.slow_reasoning_effort)
        cfg_val = _effort_to_cfg_reflect_field(effort)
        if hasattr(self.fast_llm, "cfg") and hasattr(self.fast_llm.cfg, "reflect_reasoning_effort"):
            self.fast_llm.cfg.reflect_reasoning_effort = cfg_val

        if (
            self.slow_enabled
            and self.slow_llm is not None
            and not self._is_primary_realtime()
            and str(getattr(getattr(self.slow_llm, "cfg", None), "model", "") or "").strip()
        ):
            if hasattr(self.slow_llm, "cfg") and hasattr(self.slow_llm.cfg, "reflect_reasoning_effort"):
                self.slow_llm.cfg.reflect_reasoning_effort = cfg_val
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
            fast_reasoning_effort=self.fast_reasoning_effort,
            slow_reasoning_effort=self.slow_reasoning_effort,
        )

    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
        self._sync_fast_cfg_effort()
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
    """Direct isolated JSON request across all 3 protocols (`openai_completions`, `openai_responses`, `anthropic_messages`)."""
    from skydive_agent.config import sanitize_api_token
    from skydive_agent.llm.client import LLMCallResult, _is_temperature_rejection, _with_rescue_instruction

    spec = _resolve_llm_spec(iso_client)
    st = _get_adaptive_state(iso_client)
    raw_base_url = str(getattr(iso_client.cfg, "base_url", "") or "")
    raw_model = str(getattr(iso_client.cfg, "model", "") or "")
    base_max = 1024 if effort == "disabled" else max(2048, int(getattr(iso_client.cfg, "reflect_max_tokens", 2048) or 2048))
    endpoint = resolve_wire_endpoint(raw_base_url, spec.protocol) if raw_base_url else iso_client._endpoint()
    raw_key = sanitize_api_token(iso_client.cfg.api_key()) if callable(getattr(iso_client.cfg, "api_key", None)) else ""
    headers = build_wire_headers(iso_client._headers(), raw_key or "", spec.protocol)
    client = iso_client._client

    t0 = time.perf_counter()
    resp: httpx.Response | None = None
    for _ in range(4):
        payload = build_slot_payload(
            model=raw_model,
            base_url=raw_base_url,
            messages=messages,
            stream=False,
            base_max_tokens=base_max,
            temperature=getattr(iso_client.cfg, "action_temperature" if effort == "disabled" else "reflect_temperature", None),
            omit_temperature=bool(getattr(iso_client, "_omit_temperature", False)),
            json_mode=True,
            spec=spec,
            requested_effort=effort,
            is_reflection=True,
            forced_min_effort=st["forced_min_effort"],
            stripped_params=st["stripped_params"],
            force_max_completion_tokens=st["force_max_completion_tokens"],
        )
        resp = await client.post(endpoint, headers=headers, json=payload)
        if resp.status_code < 400:
            break
        err_text = (resp.text or "")[:360]
        if "temperature" in payload and _is_temperature_rejection(resp.status_code, err_text):
            iso_client._omit_temperature = True
            continue
        rec = classify_recoverable_400(resp.status_code, err_text, payload)
        if rec is not None and _apply_400_recovery(iso_client, rec[0], rec[1]):
            continue
        break

    assert resp is not None
    if resp.status_code >= 400:
        raise RuntimeError(f"Playbook JSON LLM HTTP {resp.status_code}: {resp.text[:300]}")

    data = resp.json()
    content, reasoning, usage = parse_non_stream_response(data, spec.protocol)

    if not content and reasoning:
        rescue_instruction = (
            f"[Completed reasoning excerpt]\n{reasoning[-2000:]}\n\n"
            "Output ONLY the final strict JSON object requested by the user prompt."
        )
        rescue_msgs = _with_rescue_instruction(messages, rescue_instruction)
        rescue_payload = build_slot_payload(
            model=raw_model,
            base_url=raw_base_url,
            messages=rescue_msgs,
            stream=False,
            base_max_tokens=512,
            temperature=getattr(iso_client.cfg, "action_temperature", None),
            omit_temperature=bool(getattr(iso_client, "_omit_temperature", False)),
            json_mode=True,
            spec=spec,
            requested_effort="disabled",
            is_reflection=False,
            forced_min_effort=st["forced_min_effort"],
            stripped_params=st["stripped_params"],
            force_max_completion_tokens=st["force_max_completion_tokens"],
        )
        r2 = await client.post(endpoint, headers=headers, json=rescue_payload)
        if r2.status_code < 400:
            c2, _, _ = parse_non_stream_response(r2.json(), spec.protocol)
            if c2:
                content = c2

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
    base_llm = unwrap_llm_proxy(llm)
    target = base_llm.active_slow_client() if isinstance(base_llm, DualBrainRouterLLM) else base_llm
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
        is_kimi = callable(getattr(target, "_is_kimi_endpoint", None)) and target._is_kimi_endpoint()
        if not is_kimi:
            spec = _resolve_llm_spec(target)
            if not spec.supports_disable and spec.supports_thinking:
                is_kimi = True
        if is_kimi and eff == "disabled":
            eff = "low"
        iso_cfg.reflect_reasoning_effort = _effort_to_cfg_reflect_field(eff)
        max_tok = 2048 if eff != "disabled" else 1024
        cur_max = getattr(iso_cfg, "reflect_max_tokens", max_tok)
        iso_cfg.reflect_max_tokens = (
            max(int(cur_max) if cur_max else 0, max_tok)
            if eff != "disabled"
            else min(int(cur_max) if cur_max else max_tok, max_tok)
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
    """Mounts unified multi-protocol & symmetrical two-slot thinking control onto `SkyDiveRuntime`."""

    name = "dual_brain"

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.llm.client as client_mod
        from skydive_agent.config import sanitize_api_token
        from skydive_agent.llm.client import LLMCallResult, _is_temperature_rejection, _with_rescue_instruction

        if getattr(client_mod.UnifiedDualModeLLM, "_pf_unified_dialect_patched", False):
            return

        orig_for_session = client_mod.UnifiedDualModeLLM.for_session
        orig_prefill = client_mod.UnifiedDualModeLLM.prefill_cache

        def _patched_for_session(self_llm: Any, session_id: str) -> Any:
            child = orig_for_session(self_llm, session_id)
            if hasattr(self_llm, "_pf_adaptive_state"):
                st = _get_adaptive_state(self_llm)
                child._pf_adaptive_state = {
                    "forced_min_effort": st["forced_min_effort"],
                    "stripped_params": set(st["stripped_params"]),
                    "force_max_completion_tokens": bool(st["force_max_completion_tokens"]),
                }
            return child

        def _patched_endpoint(self_llm: Any) -> str:
            spec = _resolve_llm_spec(self_llm)
            return resolve_wire_endpoint(self_llm.cfg.base_url, spec.protocol)

        def _patched_build_fast_action_payload(self_llm: Any, messages: list[dict[str, Any]]) -> dict[str, Any]:
            spec = _resolve_llm_spec(self_llm)
            st = _get_adaptive_state(self_llm)
            req_eff = normalize_fast_reasoning_effort(getattr(self_llm.cfg, "pf_fast_effort", "disabled"))
            return build_slot_payload(
                model=self_llm.cfg.model,
                base_url=self_llm.cfg.base_url,
                messages=messages,
                stream=True,
                base_max_tokens=int(getattr(self_llm.cfg, "action_max_tokens", 768) or 768),
                temperature=getattr(self_llm.cfg, "action_temperature", None),
                omit_temperature=bool(getattr(self_llm, "_omit_temperature", False)),
                json_mode=False,
                spec=spec,
                requested_effort=req_eff,
                is_reflection=False,
                forced_min_effort=st["forced_min_effort"],
                stripped_params=st["stripped_params"],
                force_max_completion_tokens=st["force_max_completion_tokens"],
            )

        def _patched_build_low_reflect_payload(
            self_llm: Any,
            messages: list[dict[str, Any]],
            *,
            verifying: bool = False,
        ) -> dict[str, Any]:
            spec = _resolve_llm_spec(self_llm)
            st = _get_adaptive_state(self_llm)
            req_eff = _cfg_reflect_field_to_effort(getattr(self_llm.cfg, "reflect_reasoning_effort", "low"))
            if verifying and req_eff != "disabled" and spec.supports_thinking and spec.supports_effort:
                if "max" in spec.supported_efforts:
                    req_eff = "max"
                elif "high" in spec.supported_efforts:
                    req_eff = "high"
            return build_slot_payload(
                model=self_llm.cfg.model,
                base_url=self_llm.cfg.base_url,
                messages=messages,
                stream=False,
                base_max_tokens=int(getattr(self_llm.cfg, "reflect_max_tokens", 4096) or 4096),
                temperature=getattr(self_llm.cfg, "reflect_temperature", None),
                omit_temperature=bool(getattr(self_llm, "_omit_temperature", False)),
                json_mode=True,
                spec=spec,
                requested_effort=req_eff,
                is_reflection=True,
                forced_min_effort=st["forced_min_effort"],
                stripped_params=st["stripped_params"],
                force_max_completion_tokens=st["force_max_completion_tokens"],
            )

        async def _patched_stream_fast_action(self_llm: Any, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
            init_spec = _resolve_llm_spec(self_llm)
            if init_spec.protocol == "openai_completions":
                await self_llm._ensure_dedup_probe()
            self_llm.last_usage = {}
            self_llm.last_ttft_ms = None
            t0 = time.perf_counter()

            force_keys: set[str] | None = None
            dedup_retried = False
            for _ in range(4):
                spec = _resolve_llm_spec(self_llm)
                if spec.protocol == "openai_completions":
                    wire_msgs, newly_sent = self_llm._compress_images(messages, force_upload_keys=force_keys)
                else:
                    wire_msgs, newly_sent = messages, []
                payload = self_llm.build_fast_action_payload(wire_msgs)
                endpoint = resolve_wire_endpoint(self_llm.cfg.base_url, spec.protocol)
                raw_key = sanitize_api_token(self_llm.cfg.api_key()) or ""
                headers = build_wire_headers(self_llm._headers(), raw_key, spec.protocol)
                yielded_any = False
                try:
                    async with self_llm._client.stream("POST", endpoint, headers=headers, json=payload) as resp:
                        if spec.protocol == "openai_completions" and resp.status_code == 409 and not dedup_retried:
                            dedup_retried = True
                            raw_err = await resp.aread()
                            try:
                                missing = set(json.loads(raw_err).get("missing_keys") or [])
                            except Exception:
                                missing = set(self_llm._uploaded_img_keys)
                            self_llm._uploaded_img_keys.difference_update(missing)
                            force_keys = missing or set(self_llm._uploaded_img_keys)
                            continue
                        if resp.status_code in (502, 503, 504) and self_llm._activate_fallback(f"HTTP {resp.status_code}"):
                            force_keys = None
                            continue
                        if resp.status_code >= 400:
                            body = (await resp.aread()).decode("utf-8", errors="replace")[:360]
                            if "temperature" in payload and _is_temperature_rejection(resp.status_code, body):
                                self_llm._omit_temperature = True
                                continue
                            rec = classify_recoverable_400(resp.status_code, body, payload)
                            if rec is not None and _apply_400_recovery(self_llm, rec[0], rec[1]):
                                continue
                            raise RuntimeError(f"Fast action LLM HTTP {resp.status_code}: {body[:300]}")
                        self_llm._uploaded_img_keys.update(newly_sent)
                        async for line in resp.aiter_lines():
                            if not line or not line.startswith("data:"):
                                continue
                            data_str = line[5:].strip()
                            if not data_str or data_str == "[DONE]":
                                if data_str == "[DONE]":
                                    break
                                continue
                            try:
                                ev = json.loads(data_str)
                            except json.JSONDecodeError:
                                continue
                            if not isinstance(ev, dict):
                                continue
                            content, usage_obj, err_msg = extract_stream_sse_delta(ev, spec.protocol)
                            if err_msg:
                                raise RuntimeError(err_msg)
                            if usage_obj is not None:
                                self_llm.last_usage = normalize_usage_dict(
                                    usage_obj,
                                    spec.protocol,
                                    self_llm.last_usage,
                                )
                            if content:
                                if self_llm.last_ttft_ms is None:
                                    self_llm.last_ttft_ms = (time.perf_counter() - t0) * 1000.0
                                yielded_any = True
                                yield content
                        break
                except (httpx.ConnectError, httpx.ConnectTimeout, httpx.RemoteProtocolError, httpx.ReadTimeout) as exc:
                    if not yielded_any and self_llm._activate_fallback(type(exc).__name__):
                        force_keys = None
                        continue
                    raise

        async def _patched_reflect(self_llm: Any, messages: list[dict[str, Any]], *, verifying: bool) -> LLMCallResult:
            spec = _resolve_llm_spec(self_llm)
            if spec.protocol == "openai_completions":
                await self_llm._ensure_dedup_probe()
            t0 = time.perf_counter()
            force_keys: set[str] | None = None
            resp: httpx.Response | None = None
            dedup_retried = False
            wire_msgs = messages
            for _ in range(4):
                spec = _resolve_llm_spec(self_llm)
                if spec.protocol == "openai_completions":
                    wire_msgs, newly_sent = self_llm._compress_images(messages, force_upload_keys=force_keys)
                else:
                    wire_msgs, newly_sent = messages, []
                try:
                    payload = self_llm.build_low_reflect_payload(wire_msgs, verifying=verifying)
                except TypeError:
                    payload = self_llm.build_low_reflect_payload(wire_msgs)
                endpoint = resolve_wire_endpoint(self_llm.cfg.base_url, spec.protocol)
                raw_key = sanitize_api_token(self_llm.cfg.api_key()) or ""
                headers = build_wire_headers(self_llm._headers(), raw_key, spec.protocol)
                try:
                    resp = await self_llm._client.post(endpoint, headers=headers, json=payload)
                except (httpx.ConnectError, httpx.ConnectTimeout, httpx.RemoteProtocolError, httpx.ReadTimeout) as exc:
                    if self_llm._activate_fallback(type(exc).__name__):
                        force_keys = None
                        continue
                    raise
                if spec.protocol == "openai_completions" and resp.status_code == 409 and not dedup_retried:
                    dedup_retried = True
                    try:
                        missing = set(resp.json().get("missing_keys") or [])
                    except Exception:
                        missing = set(self_llm._uploaded_img_keys)
                    self_llm._uploaded_img_keys.difference_update(missing)
                    force_keys = missing or set(self_llm._uploaded_img_keys)
                    continue
                if resp.status_code in (502, 503, 504) and self_llm._activate_fallback(f"HTTP {resp.status_code}"):
                    force_keys = None
                    continue
                err_head = (resp.text or "")[:360]
                if "temperature" in payload and _is_temperature_rejection(resp.status_code, err_head):
                    self_llm._omit_temperature = True
                    continue
                rec = classify_recoverable_400(resp.status_code, err_head, payload)
                if rec is not None and _apply_400_recovery(self_llm, rec[0], rec[1]):
                    continue
                if resp.status_code < 400:
                    self_llm._uploaded_img_keys.update(newly_sent)
                break

            assert resp is not None
            elapsed_ms = (time.perf_counter() - t0) * 1000.0
            if resp.status_code >= 400:
                raise RuntimeError(f"Reflection LLM HTTP {resp.status_code}: {resp.text[:300]}")
            data = resp.json()
            content, reasoning, usage = parse_non_stream_response(data, spec.protocol)
            self_llm.last_usage = usage
            if not content and reasoning and not verifying:
                st = _get_adaptive_state(self_llm)
                rescue_instruction = (
                    f"[Completed reasoning excerpt]\n{reasoning[-2000:]}\n\n"
                    "Output ONLY the final valid JSON object with exact keys: "
                    "task_completed, should_continue, next_action_plan."
                )
                rescue_msgs = _with_rescue_instruction(wire_msgs, rescue_instruction)
                rescue_payload = build_slot_payload(
                    model=self_llm.cfg.model,
                    base_url=self_llm.cfg.base_url,
                    messages=rescue_msgs,
                    stream=False,
                    base_max_tokens=512,
                    temperature=getattr(self_llm.cfg, "action_temperature", None),
                    omit_temperature=bool(getattr(self_llm, "_omit_temperature", False)),
                    json_mode=True,
                    spec=spec,
                    requested_effort="disabled",
                    is_reflection=False,
                    forced_min_effort=st["forced_min_effort"],
                    stripped_params=st["stripped_params"],
                    force_max_completion_tokens=st["force_max_completion_tokens"],
                )
                endpoint = resolve_wire_endpoint(self_llm.cfg.base_url, spec.protocol)
                raw_key = sanitize_api_token(self_llm.cfg.api_key()) or ""
                headers = build_wire_headers(self_llm._headers(), raw_key, spec.protocol)
                r2 = await self_llm._client.post(endpoint, headers=headers, json=rescue_payload)
                if r2.status_code < 400:
                    c2, _, _ = parse_non_stream_response(r2.json(), spec.protocol)
                    if c2:
                        content = c2
                elapsed_ms = (time.perf_counter() - t0) * 1000.0
            return LLMCallResult(
                content=content,
                reasoning_content=reasoning,
                elapsed_ms=elapsed_ms,
                usage=usage,
            )

        async def _patched_prefill_cache(self_llm: Any, messages: list[dict[str, Any]]) -> float:
            spec = _resolve_llm_spec(self_llm)
            if spec.protocol != "openai_completions":
                return 0.0
            return await orig_prefill(self_llm, messages)

        async def _patched_detect_max_model_len(self_llm: Any) -> int | None:
            return await detect_strict_endpoint_max_model_len(self_llm)

        client_mod.UnifiedDualModeLLM.for_session = _patched_for_session
        client_mod.UnifiedDualModeLLM._endpoint = _patched_endpoint
        client_mod.UnifiedDualModeLLM.build_fast_action_payload = _patched_build_fast_action_payload
        client_mod.UnifiedDualModeLLM.build_low_reflect_payload = _patched_build_low_reflect_payload
        client_mod.UnifiedDualModeLLM.stream_fast_action = _patched_stream_fast_action
        client_mod.UnifiedDualModeLLM._reflect = _patched_reflect
        client_mod.UnifiedDualModeLLM.prefill_cache = _patched_prefill_cache
        client_mod.UnifiedDualModeLLM.detect_max_model_len = _patched_detect_max_model_len
        client_mod.UnifiedDualModeLLM._pf_unified_dialect_patched = True

    def on_bridge_init(self, bridge: Any) -> None:
        bridge.fast_llm_protocol = "deepseek"
        bridge._pf_fast_proto_pending_sync = False
        bridge.fast_thinking_format = "auto"
        bridge.fast_reasoning_effort = "disabled"

        bridge.slow_llm_enabled = False
        bridge.slow_llm_url = ""
        bridge.slow_llm_model = ""
        bridge.slow_llm_dialect = ""
        bridge.slow_llm_protocol = "deepseek"
        bridge.slow_thinking_format = "auto"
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
            rt_llm = unwrap_llm_proxy(getattr(rt, "llm", None))
            if rt_llm is not None and callable(getattr(rt_llm, "clear_secrets", None)):
                rt_llm.clear_secrets()
            ref_llm = unwrap_llm_proxy(getattr(getattr(rt, "reflector", None), "llm", None))
            if ref_llm is not None and ref_llm is not rt_llm and callable(getattr(ref_llm, "clear_secrets", None)):
                ref_llm.clear_secrets()

    def _sync_bridge_runtimes(self, bridge: Any) -> None:
        from skydive_agent.config import sanitize_api_token, sanitize_ascii_field
        from skydive_agent.llm.client import UnifiedDualModeLLM
        from skydive_agent.llm.realtime_bridge import resolve_realtime_provider

        fast_effort = normalize_fast_reasoning_effort(getattr(bridge, "fast_reasoning_effort", "disabled"))
        fast_proto = normalize_protocol(getattr(bridge, "fast_llm_protocol", "deepseek"))
        pending_proto_sync = bool(getattr(bridge, "_pf_fast_proto_pending_sync", False))
        bridge._pf_fast_proto_pending_sync = False
        fast_tf = normalize_thinking_format(getattr(bridge, "fast_thinking_format", "auto"))

        slow_effort = normalize_slow_reasoning_effort(getattr(bridge, "slow_reasoning_effort", "low"))
        slow_on = bool(getattr(bridge, "slow_llm_enabled", False))
        cfg_slow_url = sanitize_ascii_field(getattr(bridge, "slow_llm_url", "")).rstrip("/")
        cfg_slow_model = sanitize_ascii_field(getattr(bridge, "slow_llm_model", ""))
        cfg_slow_dialect = sanitize_ascii_field(getattr(bridge, "slow_llm_dialect", "")).strip().lower()
        cfg_slow_proto = normalize_protocol(
            getattr(bridge, "slow_llm_protocol", "") or cfg_slow_dialect or fast_proto
        )
        cfg_slow_tf = normalize_thinking_format(getattr(bridge, "slow_thinking_format", "auto"))
        cfg_slow_key = sanitize_api_token(getattr(bridge, "_slow_llm_api_key", ""))
        key_inherited = bool(getattr(bridge, "slow_llm_key_inherited", True))

        for rt in _iter_bridge_runtimes(bridge):
            # Enforce unified pixel coordinate space on desktop targets so Fast & Slow plans never drift.
            if getattr(getattr(rt, "cfg", None), "agent", None) is not None:
                if str(rt.cfg.agent.device_target or "").lower() not in ("android", "phone"):
                    prev_coord_space = str(rt.cfg.agent.coord_space or "").lower()
                    rt.cfg.agent.coord_space = "pixel"
                    if (
                        prev_coord_space != "pixel"
                        and len(getattr(getattr(rt, "memory", None), "_turns", []) or []) == 0
                        and callable(getattr(rt, "sync_target_prompt", None))
                    ):
                        try:
                            rt.sync_target_prompt()
                        except Exception:
                            pass

            cur_rt_llm = getattr(rt, "llm", None)
            unwrapped_rt_llm = unwrap_llm_proxy(cur_rt_llm)
            raw_llm = unwrapped_rt_llm.fast_llm if isinstance(unwrapped_rt_llm, DualBrainRouterLLM) else unwrapped_rt_llm
            if raw_llm is None:
                continue

            is_rt_mode = False
            if hasattr(raw_llm, "cfg") and raw_llm.cfg is not None:
                raw_d = sanitize_ascii_field(getattr(raw_llm.cfg, "dialect", "")).strip().lower()
                if pending_proto_sync:
                    eff_fast_proto = fast_proto
                    if raw_d not in ("openai_realtime", "gemini_live") or eff_fast_proto in (
                        "openai_realtime",
                        "gemini_live",
                    ):
                        raw_llm.cfg.dialect = eff_fast_proto
                elif raw_d in ("openai_responses", "anthropic_messages", "openai_realtime", "gemini_live"):
                    eff_fast_proto = normalize_protocol(raw_d)
                    bridge.fast_llm_protocol = eff_fast_proto
                else:
                    eff_fast_proto = fast_proto
                raw_llm.cfg.pf_protocol = eff_fast_proto
                raw_llm.cfg.pf_thinking_format = fast_tf
                raw_llm.cfg.pf_fast_effort = fast_effort
                raw_llm.cfg.reflect_reasoning_effort = _effort_to_cfg_reflect_field(slow_effort)
                try:
                    is_rt_mode = resolve_realtime_provider(raw_llm.cfg) is not None
                except Exception:
                    is_rt_mode = eff_fast_proto in ("openai_realtime", "gemini_live")

            eff_slow_on = bool(slow_on and not is_rt_mode and (cfg_slow_model or cfg_slow_url))
            slow_client = None

            if eff_slow_on and hasattr(raw_llm, "cfg") and raw_llm.cfg is not None:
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
                slow_cfg.pf_protocol = cfg_slow_proto
                slow_cfg.pf_thinking_format = cfg_slow_tf
                slow_cfg.reflect_reasoning_effort = _effort_to_cfg_reflect_field(slow_effort)
                if not key_inherited:
                    slow_cfg.api_key_value = cfg_slow_key
                    slow_cfg.api_key_cleared = cfg_slow_key == ""
                elif cfg_slow_key:
                    slow_cfg.api_key_value = cfg_slow_key
                    slow_cfg.api_key_cleared = False
                else:
                    # Inherit primary Fast Slot key only when sharing the exact same endpoint URL.
                    same_url = eff_url.rstrip("/").lower() == sanitize_ascii_field(raw_llm.cfg.base_url).rstrip("/").lower()
                    if same_url:
                        slow_cfg.api_key_value = raw_llm.cfg.api_key_value
                        slow_cfg.api_key_cleared = raw_llm.cfg.api_key_cleared
                    else:
                        slow_cfg.api_key_value = ""
                        slow_cfg.api_key_cleared = True

                existing_slow = unwrapped_rt_llm.slow_llm if isinstance(unwrapped_rt_llm, DualBrainRouterLLM) else None
                if (
                    isinstance(existing_slow, UnifiedDualModeLLM)
                    and existing_slow is not raw_llm
                    and existing_slow.cfg.base_url == slow_cfg.base_url
                    and existing_slow.cfg.model == slow_cfg.model
                ):
                    existing_slow.cfg.dialect = slow_cfg.dialect
                    existing_slow.cfg.pf_protocol = slow_cfg.pf_protocol
                    existing_slow.cfg.pf_thinking_format = slow_cfg.pf_thinking_format
                    existing_slow.cfg.api_key_value = slow_cfg.api_key_value
                    existing_slow.cfg.api_key_cleared = slow_cfg.api_key_cleared
                    existing_slow.cfg.reflect_reasoning_effort = slow_cfg.reflect_reasoning_effort
                    slow_client = existing_slow
                else:
                    shared_http = getattr(raw_llm, "_client", None)
                    sid = getattr(raw_llm, "session_id", None)
                    slow_client = UnifiedDualModeLLM(slow_cfg, http_client=shared_http, session_id=sid)

            prev_slow = unwrapped_rt_llm.slow_llm if isinstance(unwrapped_rt_llm, DualBrainRouterLLM) else None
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

            _reset_slot_adaptive_state_if_changed(raw_llm)
            if slow_client is not None:
                _reset_slot_adaptive_state_if_changed(slow_client)

            if isinstance(unwrapped_rt_llm, DualBrainRouterLLM):
                unwrapped_rt_llm.fast_llm = raw_llm
                unwrapped_rt_llm.slow_llm = slow_client
                unwrapped_rt_llm.slow_enabled = eff_slow_on
                unwrapped_rt_llm.fast_reasoning_effort = fast_effort
                unwrapped_rt_llm.slow_reasoning_effort = slow_effort
                unwrapped_rt_llm._sync_fast_cfg_effort()
                router = unwrapped_rt_llm
            else:
                router = DualBrainRouterLLM(
                    raw_llm,
                    slow_llm=slow_client,
                    slow_enabled=eff_slow_on,
                    fast_reasoning_effort=fast_effort,
                    slow_reasoning_effort=slow_effort,
                )

            if isinstance(cur_rt_llm, _ContextOverflowGuardLLMProxy):
                object.__setattr__(cur_rt_llm, "_inner", router)
            else:
                rt.llm = router

            if getattr(rt, "reflector", None) is not None:
                cur_ref_llm = getattr(rt.reflector, "llm", None)
                if isinstance(cur_ref_llm, _ContextOverflowGuardLLMProxy):
                    object.__setattr__(cur_ref_llm, "_inner", router)
                else:
                    rt.reflector.llm = router
            reconcile_runtime_context_window(rt)

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        from skydive_agent.config import sanitize_api_token, sanitize_ascii_field

        fast_obj = pf_cfg.get("fast_llm") if isinstance(pf_cfg.get("fast_llm"), dict) else {}
        slow_obj = pf_cfg.get("slow_llm") if isinstance(pf_cfg.get("slow_llm"), dict) else {}

        if "protocol" in fast_obj or "dialect" in fast_obj or "fast_protocol" in pf_cfg:
            raw_fp = fast_obj.get("protocol", fast_obj.get("dialect", pf_cfg.get("fast_protocol", "deepseek")))
            if isinstance(raw_fp, str):
                bridge.fast_llm_protocol = normalize_protocol(raw_fp)
                bridge._pf_fast_proto_pending_sync = True

        if "thinking_format" in fast_obj or "fast_thinking_format" in pf_cfg:
            raw_ftf = fast_obj.get("thinking_format", pf_cfg.get("fast_thinking_format", "auto"))
            if isinstance(raw_ftf, str):
                bridge.fast_thinking_format = normalize_thinking_format(raw_ftf)

        if "reasoning_effort" in fast_obj or "fast_reasoning_effort" in pf_cfg:
            raw_feff = fast_obj.get("reasoning_effort", pf_cfg.get("fast_reasoning_effort", "disabled"))
            bridge.fast_reasoning_effort = normalize_fast_reasoning_effort(raw_feff)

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

        if "protocol" in slow_obj or "dialect" in slow_obj or "slow_protocol" in pf_cfg:
            raw_sp = slow_obj.get("protocol", slow_obj.get("dialect", pf_cfg.get("slow_protocol", "")))
            if isinstance(raw_sp, str) and raw_sp.strip():
                bridge.slow_llm_protocol = normalize_protocol(raw_sp)

        if "thinking_format" in slow_obj or "slow_thinking_format" in pf_cfg:
            raw_stf = slow_obj.get("thinking_format", pf_cfg.get("slow_thinking_format", "auto"))
            if isinstance(raw_stf, str):
                bridge.slow_thinking_format = normalize_thinking_format(raw_stf)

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
            bridge.slow_llm_protocol = getattr(bridge, "fast_llm_protocol", "deepseek")
            bridge.slow_thinking_format = getattr(bridge, "fast_thinking_format", "auto")
            bridge.slow_llm_key_inherited = True

        self._sync_bridge_runtimes(bridge)

    def export_config(self, bridge: Any) -> dict[str, Any]:
        return {
            "fast_llm": {
                "protocol": normalize_protocol(getattr(bridge, "fast_llm_protocol", "deepseek")),
                "thinking_format": normalize_thinking_format(getattr(bridge, "fast_thinking_format", "auto")),
                "reasoning_effort": normalize_fast_reasoning_effort(
                    getattr(bridge, "fast_reasoning_effort", "disabled")
                ),
            },
            "slow_llm": {
                "enabled": bool(getattr(bridge, "slow_llm_enabled", False)),
                "url": str(getattr(bridge, "slow_llm_url", "") or ""),
                "model": str(getattr(bridge, "slow_llm_model", "") or ""),
                "dialect": str(getattr(bridge, "slow_llm_dialect", "") or ""),
                "protocol": normalize_protocol(getattr(bridge, "slow_llm_protocol", "deepseek")),
                "thinking_format": normalize_thinking_format(getattr(bridge, "slow_thinking_format", "auto")),
                "has_api_key": bool(getattr(bridge, "_slow_llm_api_key", "")),
                "inherit_key": bool(getattr(bridge, "slow_llm_key_inherited", True)),
                "reasoning_effort": normalize_slow_reasoning_effort(
                    getattr(bridge, "slow_reasoning_effort", "low")
                ),
            },
        }
