"""Plugin: Runtime loop guards, step budget management, proxy env hygiene, DSML cleanup, and VAD/ASR memory guards.

Protects unmodified upstream `SkyDiveRuntime` against:
  1. Bracketed IPv6 `[::1]` entries in Windows `NO_PROXY` crashing `httpx` URL parsing.
  2. Inline DSML `string="true"` parameter attributes leaking into plain-text action lines, and
     malformed/unclosed-quote DSML invocations (e.g. `<｜｜DSML｜｜ invoke name="zoom 0 520 1280 720</｜｜DSML｜｜ parameter>`).
  3. Premature task completion under `reflect_mode="smart"` when Step 1 only emits an
     opening `say "..."` acknowledgement without `done` or any GUI action.
  4. Silent `max_steps_per_task` exhaustion without recording a `[SYSTEM NOTICE]` in memory.
  5. Eager local SenseVoice-Small prewarm on `POST /v1/config` (~1.1 GB private commit on idle/text sessions).
  6. `SileroVAD` falling back to `-50 dBFS` `EnergyVAD` when Python `onnxruntime` is absent (drives
     `silero_vad.onnx` lazily via bundled `sherpa_onnx.VadModel` instead).
  7. Unbounded VAD `_utterance` growth + quadratic O(T^2) SenseVoice Transformer memory/CPU explosion
     on continuous ambient noise or long audio streams.
"""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import re
import threading
from typing import Any

from . import BridgePlugin, PluginManager

MAX_VAD_UTTERANCE_MS = 25_000.0
MAX_VAD_PARTIAL_MS = 12_000.0
MAX_VAD_PRE_ROLL_MS = 2_000.0
MAX_LOCAL_ASR_SECONDS = 30.0
_FALLBACK_ENERGY_DBFS = -38.0
_DEFAULT_DSML_PAT = r"(?:｜｜DSML｜｜|\|\|DSML\|\||[｜|]DSML[｜|])"
MIN_CONTEXT_MAX_TOKENS = 16384
MAX_CONTEXT_MAX_TOKENS = 1048576
DEFAULT_CONTEXT_MAX_TOKENS = 131072

_CONTEXT_LEN_KEYS = ("max_model_len", "context_length", "max_context_length", "input_token_limit")
_CONTEXT_OVERFLOW_MARKERS = (
    "context_length_exceeded",
    "maximum context length",
    "maximum model length",
    "maximum number of tokens",
    "model's context length",
    "max_seq_len",
    "prompt is too long",
    "input tokens exceed",
    "input token count",
    "exceed context limit",
    "exceeded model token limit",
    "range of input length",
    "context window",
    "reduce the length of the messages",
)
_CONTEXT_OVERFLOW_LIMIT_RES = (
    re.compile(
        r"(?:maximum context length is|maximum model length(?:\s+is|\s+of)?|model's context length|context length is)\s*\(?(\d{4,7})\b",
        re.IGNORECASE,
    ),
    re.compile(
        r'\b(?:max_context_length|max_model_len|max_seq_len)["\']?\s*(?:[:=]|\bis\b)\s*(\d{4,7})\b',
        re.IGNORECASE,
    ),
    re.compile(
        r"maximum number of tokens allowed\s*\(?(\d{4,7})\)?",
        re.IGNORECASE,
    ),
    re.compile(
        r">\s*(\d{4,7})\s*(?:maximum|max\b|tokens?\s+max)",
        re.IGNORECASE,
    ),
    re.compile(
        r"(?:exceeds?\s+context\s+limit\s*:\s*)?\d+\s*\)?\s*\+\s*(?:prompt\s*\(?)?\d+\s*\)?\s*>\s*(\d{4,7})\b",
        re.IGNORECASE,
    ),
    re.compile(
        r"(?:context window|context limit|model token limit)(?:\s+is|\s+of|\s*[:=])\s*(\d{4,7})\b",
        re.IGNORECASE,
    ),
)


def _clamp_context_max_tokens(val: Any) -> int:
    try:
        n = int(val)
    except (TypeError, ValueError):
        return DEFAULT_CONTEXT_MAX_TOKENS
    if n <= 0:
        return DEFAULT_CONTEXT_MAX_TOKENS
    return max(MIN_CONTEXT_MAX_TOKENS, min(MAX_CONTEXT_MAX_TOKENS, n))


def _extract_model_entry_context_len(item: dict[str, Any]) -> int | None:
    for key in _CONTEXT_LEN_KEYS:
        val = item.get(key)
        if isinstance(val, int) and not isinstance(val, bool) and val >= 4096:
            return int(val)
    return None


def _is_context_overflow_error(msg: str) -> tuple[bool, int | None]:
    if not msg:
        return False, None
    low = msg.lower()
    if not any(marker in low for marker in _CONTEXT_OVERFLOW_MARKERS):
        return False, None
    for rx in _CONTEXT_OVERFLOW_LIMIT_RES:
        m = rx.search(msg)
        if m:
            try:
                lim = int(m.group(1))
                if lim >= 4096:
                    return True, lim
            except ValueError:
                pass
    return True, None


async def detect_strict_endpoint_max_model_len(self_llm: Any) -> int | None:
    """Query `/models` and return context length strictly for the active model ID."""
    cfg_llm = getattr(self_llm, "cfg", None)
    target_model = str(getattr(cfg_llm, "model", "") or "").strip()
    base_url = str(getattr(cfg_llm, "base_url", "") or "").strip()
    if not target_model or not base_url:
        return None
    raw_proto = str(getattr(cfg_llm, "pf_protocol", "") or getattr(cfg_llm, "dialect", "") or "").strip().lower()
    if raw_proto in ("openai_realtime", "gemini_live"):
        return None
    try:
        proto_norm = raw_proto or "deepseek"
        wire_ep = base_url.rstrip("/")
        headers = self_llm._headers() if callable(getattr(self_llm, "_headers", None)) else {}
        try:
            from .llm_dialect import (
                _wire_protocol_from_channel,
                build_wire_headers,
                normalize_protocol,
                resolve_wire_endpoint,
            )
            from skydive_agent.config import sanitize_api_token

            if normalize_protocol(proto_norm) in ("openai_realtime", "gemini_live"):
                return None
            proto_norm = _wire_protocol_from_channel(proto_norm, base_url)
            resolved = resolve_wire_endpoint(base_url, proto_norm)
            if resolved:
                wire_ep = resolved
            raw_key = (
                sanitize_api_token(cfg_llm.api_key())
                if callable(getattr(cfg_llm, "api_key", None))
                else ""
            ) or ""
            headers = build_wire_headers(headers, raw_key, proto_norm)
        except Exception:
            pass
        for suffix in ("/chat/completions", "/responses", "/messages"):
            if wire_ep.lower().endswith(suffix):
                wire_ep = wire_ep[: -len(suffix)].rstrip("/")
                break
        if not wire_ep:
            return None
        url = f"{wire_ep}/models"
        resp = await self_llm._client.get(url, headers=headers, timeout=3.0)
        if resp.status_code >= 400:
            return None
        payload = resp.json()
        items = payload.get("data") if isinstance(payload, dict) else None
        if not isinstance(items, list):
            return None

        target_low = target_model.lower()
        exact_match: dict[str, Any] | None = None
        ci_match: dict[str, Any] | None = None
        for item in items:
            if not isinstance(item, dict):
                continue
            item_id = str(item.get("id") or "").strip()
            if item_id == target_model:
                exact_match = item
                break
            if ci_match is None and item_id.lower() == target_low:
                ci_match = item
        chosen = exact_match or ci_match
        if chosen is not None:
            return _extract_model_entry_context_len(chosen)

        suffix_matches: list[dict[str, Any]] = []
        for item in items:
            if not isinstance(item, dict):
                continue
            item_id_low = str(item.get("id") or "").strip().lower()
            if item_id_low and (
                item_id_low.endswith("/" + target_low) or target_low.endswith("/" + item_id_low)
            ):
                suffix_matches.append(item)
        if len(suffix_matches) == 1:
            return _extract_model_entry_context_len(suffix_matches[0])
        return None
    except Exception:
        return None


def _short_key_fingerprint(cfg_obj: Any) -> str:
    if cfg_obj is None:
        return ""
    try:
        raw_k = cfg_obj.api_key() if callable(getattr(cfg_obj, "api_key", None)) else getattr(cfg_obj, "api_key_value", "")
        s = str(raw_k or "").strip()
        return hashlib.sha256(s.encode("utf-8")).hexdigest()[:8] if s else ""
    except Exception:
        return ""


def _compute_runtime_window_sig(rt: Any) -> tuple[Any, ...]:
    cfg = getattr(rt, "cfg", None)
    llm_cfg = getattr(cfg, "llm", None)
    ctx_cfg = getattr(cfg, "context", None)
    llm_obj = unwrap_llm_proxy(getattr(rt, "llm", None))
    fast_client = getattr(llm_obj, "fast_llm", None) or llm_obj
    fast_c = getattr(fast_client, "cfg", None) or llm_cfg
    fast_url = str(getattr(fast_c, "base_url", "") or getattr(llm_cfg, "base_url", "") or "").strip().rstrip("/")
    fast_model = str(getattr(fast_c, "model", "") or getattr(llm_cfg, "model", "") or "").strip()
    fast_proto = str(getattr(fast_c, "pf_protocol", "") or getattr(fast_c, "dialect", "") or "").strip().lower()
    fast_key_fp = _short_key_fingerprint(fast_c) or _short_key_fingerprint(llm_cfg)
    slow_enabled = bool(getattr(llm_obj, "slow_enabled", False))
    slow_llm = getattr(llm_obj, "slow_llm", None) if slow_enabled else None
    slow_cfg = getattr(slow_llm, "cfg", None) if slow_llm is not None else None
    slow_url = str(getattr(slow_cfg, "base_url", "") or "").strip().rstrip("/") if slow_cfg is not None else ""
    slow_model = str(getattr(slow_cfg, "model", "") or "").strip() if slow_cfg is not None else ""
    slow_proto = (
        str(getattr(slow_cfg, "pf_protocol", "") or getattr(slow_cfg, "dialect", "") or "").strip().lower()
        if slow_cfg is not None
        else ""
    )
    slow_key_fp = _short_key_fingerprint(slow_cfg) if slow_cfg is not None else ""
    ctx_max = _clamp_context_max_tokens(getattr(ctx_cfg, "max_tokens", DEFAULT_CONTEXT_MAX_TOKENS))
    return (
        fast_url,
        fast_model,
        fast_proto,
        fast_key_fp,
        slow_enabled,
        slow_url,
        slow_model,
        slow_proto,
        slow_key_fp,
        ctx_max,
    )


def _sync_runtime_context_window(rt: Any, *, force_reset_server_len: bool = False) -> None:
    cfg = getattr(rt, "cfg", None)
    ctx_cfg = getattr(cfg, "context", None)
    mem = getattr(rt, "memory", None)
    if ctx_cfg is None or mem is None:
        return
    ctx_max = _clamp_context_max_tokens(getattr(ctx_cfg, "max_tokens", DEFAULT_CONTEXT_MAX_TOKENS))
    ctx_cfg.max_tokens = ctx_max
    if getattr(mem, "cfg", None) is not None:
        mem.cfg.max_tokens = ctx_max
    if force_reset_server_len:
        setattr(mem, "_pf_server_max_len", None)
        setattr(mem, "_pf_overflow_max_tokens", None)
        setattr(rt, "_server_len_checked", False)
    if callable(getattr(mem, "set_server_max_model_len", None)):
        mem.set_server_max_model_len(getattr(mem, "_pf_server_max_len", None))
    setattr(rt, "_pf_window_sig", _compute_runtime_window_sig(rt))


def reconcile_runtime_context_window(rt: Any, *, clear_overflow_cap: bool = False) -> bool:
    """Reset stale server max_model_len clamp whenever Fast/Slow endpoint, model, or protocol changes."""
    new_sig = _compute_runtime_window_sig(rt)
    prev_sig = getattr(rt, "_pf_window_sig", None)
    mem = getattr(rt, "memory", None)
    endpoint_changed = (
        (prev_sig is not None and new_sig[:-1] != prev_sig[:-1])
        or (
            prev_sig is None
            and (
                bool(getattr(rt, "_server_len_checked", False))
                or (mem is not None and getattr(mem, "_pf_server_max_len", None) is not None)
            )
        )
    )
    if clear_overflow_cap and mem is not None:
        setattr(mem, "_pf_overflow_max_tokens", None)
    _sync_runtime_context_window(rt, force_reset_server_len=endpoint_changed)
    return endpoint_changed


def _shrink_memory_on_context_overflow(mem: Any, parsed_limit: int | None) -> bool:
    """Lower overflow cap and force actual memory shrinkage even when local tokens under-count VLM tokens."""
    if mem is None:
        return False
    turns_before = len(getattr(mem, "_turns", []) or [])
    try:
        stats_before = mem.stats()
    except Exception:
        stats_before = {}
    est_before = int(stats_before.get("estimated_tokens", 0) or 0)
    imgs_before = int(stats_before.get("attached_images", 0) or 0)
    cur_eff = int(getattr(mem, "effective_max_tokens", DEFAULT_CONTEXT_MAX_TOKENS) or DEFAULT_CONTEXT_MAX_TOKENS)
    reserve_out = max(1024, int(getattr(getattr(mem, "cfg", None), "reserve_output_tokens", 4096) or 4096))
    has_evictable_history = turns_before > 1 or imgs_before > 1

    if parsed_limit is not None and 4096 <= parsed_limit < cur_eff:
        safe_parsed = max(MIN_CONTEXT_MAX_TOKENS, parsed_limit)
        if not has_evictable_history or est_before >= int(max(4096, safe_parsed - reserve_out) * 0.85):
            new_cap = safe_parsed
        else:
            calibrated = max(MIN_CONTEXT_MAX_TOKENS, int(est_before * 0.78) + reserve_out)
            new_cap = min(safe_parsed, calibrated)
    elif has_evictable_history:
        new_cap = max(MIN_CONTEXT_MAX_TOKENS, min(int(cur_eff * 0.75), int(est_before * 0.78) + reserve_out))
    else:
        new_cap = max(MIN_CONTEXT_MAX_TOKENS, int(cur_eff * 0.75))

    setattr(mem, "_pf_overflow_max_tokens", new_cap)
    if callable(getattr(mem, "set_server_max_model_len", None)):
        mem.set_server_max_model_len(getattr(mem, "_pf_server_max_len", None))
    try:
        if callable(getattr(mem, "_maybe_block_evict", None)):
            mem._maybe_block_evict()
        est_mid = int(mem.stats().get("estimated_tokens", 0) or 0)
        if est_mid > int(0.70 * mem.input_budget) and callable(getattr(mem, "_compact_to_target", None)):
            mem._compact_to_target(est_mid)
    except Exception:
        pass

    try:
        stats_after = mem.stats()
    except Exception:
        stats_after = {}
    est_after = int(stats_after.get("estimated_tokens", 0) or 0)
    imgs_after = int(stats_after.get("attached_images", 0) or 0)
    turns_after = len(getattr(mem, "_turns", []) or [])

    if (
        has_evictable_history
        and est_after >= int(est_before * 0.94)
        and imgs_after >= imgs_before
        and turns_after >= turns_before
    ):
        if imgs_before > 1 and callable(getattr(mem, "prune_old_images", None)):
            keep_imgs = max(1, min(3, imgs_before - 1))
            try:
                mem.prune_old_images(keep_recent_frames=keep_imgs, force=True)
            except TypeError:
                try:
                    mem.prune_old_images(keep_recent_frames=keep_imgs)
                except Exception:
                    pass
            except Exception:
                pass
        try:
            stats_after = mem.stats()
        except Exception:
            stats_after = {}
        est_after = int(stats_after.get("estimated_tokens", 0) or 0)
        imgs_after = int(stats_after.get("attached_images", 0) or 0)
        turns_after = len(getattr(mem, "_turns", []) or [])

        if (
            est_after >= int(est_before * 0.94)
            and imgs_after >= imgs_before
            and turns_after >= turns_before
            and turns_before >= 3
        ):
            compacted = False
            try:
                from .memory_compaction import _run_two_stage_compaction
                from skydive_agent.context.memory import estimate_text_tokens

                compacted = bool(
                    _run_two_stage_compaction(
                        mem,
                        estimate_tokens_fn=estimate_text_tokens,
                        keep_tail=1,
                        force_target_tokens=max(64, int(est_before * 0.65)),
                    )
                )
            except Exception:
                compacted = False
            if not compacted and callable(getattr(mem, "_compact_to_target", None)):
                prev_eff = getattr(mem, "_effective_max_tokens", None)
                mem._effective_max_tokens = max(reserve_out + 128, int(est_before * 0.72) + reserve_out)
                try:
                    mem._compact_to_target(est_before)
                except Exception:
                    pass
                if prev_eff is not None:
                    mem._effective_max_tokens = prev_eff
                if callable(getattr(mem, "set_server_max_model_len", None)):
                    mem.set_server_max_model_len(getattr(mem, "_pf_server_max_len", None))

    try:
        stats_final = mem.stats()
    except Exception:
        stats_final = {}
    est_final = int(stats_final.get("estimated_tokens", 0) or 0)
    imgs_final = int(stats_final.get("attached_images", 0) or 0)
    turns_final = len(getattr(mem, "_turns", []) or [])
    payload_shrunk = (est_final < est_before) or (imgs_final < imgs_before) or (turns_final < turns_before)
    return bool(payload_shrunk)


def _rebuild_messages_after_overflow(mem: Any, orig_messages: list[dict[str, Any]]) -> list[dict[str, Any]] | None:
    if mem is None:
        return None
    if orig_messages and orig_messages[0].get("role") == "system":
        orig_sys = str(orig_messages[0].get("content") or "")
        mem_sys = str(getattr(mem, "system_prompt", "") or "")
        if mem_sys and orig_sys != mem_sys:
            return None
    turns = getattr(mem, "_turns", None)
    if isinstance(turns, list) and turns and getattr(turns[-1], "role", "") == "user":
        if (
            len(orig_messages) >= 2
            and orig_messages[-1].get("role") == "user"
            and orig_messages[-2].get("role") == "user"
        ):
            return [*mem.messages(), orig_messages[-1]]
        return mem.messages()
    if (
        orig_messages
        and orig_messages[-1].get("role") == "user"
        and (not turns or getattr(turns[-1], "role", "") == "assistant")
    ):
        return [*mem.messages(), orig_messages[-1]]
    return None


def unwrap_llm_proxy(llm: Any) -> Any:
    """Peel any `_ContextOverflowGuardLLMProxy` wrapper layers to reach the underlying router/client."""
    cur = llm
    seen: set[int] = set()
    while isinstance(cur, _ContextOverflowGuardLLMProxy) and id(cur) not in seen:
        seen.add(id(cur))
        cur = object.__getattribute__(cur, "_inner")
    return cur


class _ContextOverflowGuardLLMProxy:
    """In-place HTTP 400 context-overflow recovery proxy around a single LLM call (never replays GUI steps)."""

    def __init__(self, inner: Any, rt: Any) -> None:
        object.__setattr__(self, "_inner", inner)
        object.__setattr__(self, "_rt", rt)

    @property
    def last_usage(self) -> Any:
        return getattr(object.__getattribute__(self, "_inner"), "last_usage", {})

    @last_usage.setter
    def last_usage(self, val: Any) -> None:
        setattr(object.__getattribute__(self, "_inner"), "last_usage", val)

    @property
    def last_ttft_ms(self) -> Any:
        return getattr(object.__getattribute__(self, "_inner"), "last_ttft_ms", None)

    @last_ttft_ms.setter
    def last_ttft_ms(self, val: Any) -> None:
        setattr(object.__getattribute__(self, "_inner"), "last_ttft_ms", val)

    def __getattr__(self, name: str) -> Any:
        inner = object.__getattribute__(self, "_inner")
        return getattr(inner, name)

    def __setattr__(self, name: str, val: Any) -> None:
        if name in ("_inner", "_rt"):
            object.__setattr__(self, name, val)
            return
        setattr(object.__getattribute__(self, "_inner"), name, val)

    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> Any:
        inner = object.__getattribute__(self, "_inner")
        rt = object.__getattribute__(self, "_rt")
        cur_msgs = messages
        for attempt in range(3):
            yielded_any = False
            try:
                async for chunk in inner.stream_fast_action(cur_msgs):
                    yielded_any = True
                    yield chunk
                return
            except Exception as exc:
                if yielded_any or attempt >= 2 or rt._cancel_event.is_set():
                    raise
                is_ovf, parsed_limit = _is_context_overflow_error(str(exc))
                if not is_ovf:
                    raise
                if not _shrink_memory_on_context_overflow(rt.memory, parsed_limit):
                    raise
                rebuilt = _rebuild_messages_after_overflow(rt.memory, cur_msgs)
                if rebuilt is None:
                    raise
                cur_msgs = rebuilt

    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> Any:
        inner = object.__getattribute__(self, "_inner")
        rt = object.__getattribute__(self, "_rt")
        cur_msgs = messages
        for attempt in range(3):
            try:
                return await inner.reflect_low_thinking(cur_msgs)
            except Exception as exc:
                if attempt >= 2 or rt._cancel_event.is_set():
                    raise
                is_ovf, parsed_limit = _is_context_overflow_error(str(exc))
                if not is_ovf:
                    raise
                if not _shrink_memory_on_context_overflow(rt.memory, parsed_limit):
                    raise
                rebuilt = _rebuild_messages_after_overflow(rt.memory, cur_msgs)
                if rebuilt is None:
                    raise
                cur_msgs = rebuilt


def _count_unescaped_quote(text: str, quote_ch: str) -> tuple[int, bool]:
    count = 0
    escaped = False
    last_unescaped_at_end = False
    last_idx = len(text) - 1
    for idx, ch in enumerate(text):
        if escaped:
            escaped = False
            continue
        if ch == "\\":
            escaped = True
            continue
        if ch == quote_ch:
            count += 1
            if idx == last_idx:
                last_unescaped_at_end = True
    return count, last_unescaped_at_end


def normalize_malformed_dsml_line(raw: str, *, dsml_pat: str | None = None) -> str:
    """Idempotently repair unclosed/misplaced quotes in DSML invoke lines without altering valid DSML blocks."""
    if not raw or "DSML" not in raw:
        return raw
    s = raw.strip()
    if not s.startswith("<"):
        return raw

    pat = dsml_pat or _DEFAULT_DSML_PAT
    calls_lead_re = re.compile(rf"^(?:</?{pat}\s*(?:function_)?calls\s*>\s*)+", re.IGNORECASE)
    calls_tail_re = re.compile(rf"(?:\s*</?{pat}\s*(?:function_)?calls\s*>)+$", re.IGNORECASE)

    lead_m = calls_lead_re.match(s)
    lead_calls = lead_m.group(0) if lead_m else ""
    rem = s[lead_m.end() :] if lead_m else s
    tail_m = calls_tail_re.search(rem)
    tail_calls = tail_m.group(0) if tail_m else ""
    inner = (rem[: tail_m.start()] if tail_m else rem).strip()
    if not inner:
        return raw

    # Case A: Multi-line or single-line block header `<...DSML... invoke name=...>[optional <...parameter...>]`
    # - Valid `<｜｜DSML｜｜ invoke name="zoom">` (`open_q == close_q` in ('"', "'")) MUST stay untouched!
    # - Malformed `<｜｜DSML｜｜ invoke name="zoom>` (missing right quote or unquoted) repairs to `name="zoom">`.
    m_hdr = re.match(
        rf"^(<{pat}\s*invoke\s+name)\s*=\s*([\"']?)([A-Za-z_][A-Za-z0-9_]*)([\"']?)\s*>(.*)$",
        inner,
        re.DOTALL,
    )
    if m_hdr:
        prefix, open_q, verb, close_q, after_gt = m_hdr.groups()
        if open_q in ('"', "'") and open_q == close_q:
            return raw
        repaired_hdr = f'{prefix}="{verb}">{after_gt}'
        return f"{lead_calls}{repaired_hdr}{tail_calls}".strip()

    # Case B: Zero-arg malformed invoke closed directly by `</...DSML...>` without `>`
    # e.g. `<｜｜DSML｜｜ invoke name="zoom_out</｜｜DSML｜｜ parameter>`
    m_zero = re.match(
        rf"^<{pat}\s*invoke\s+name\s*=\s*([\"']?)([A-Za-z_][A-Za-z0-9_]*)([\"']?)\s*"
        rf"(?:</{pat}\s*(?:invoke|parameter|(?:function_)?calls)\s*>)+$",
        inner,
        re.IGNORECASE,
    )
    if m_zero:
        return m_zero.group(2)

    # Case C: Malformed single-line invoke with inline positional arguments
    # e.g. `<｜｜DSML｜｜ invoke name="zoom 0 520 1280 720</｜｜DSML｜｜ parameter>`
    #      `<｜｜DSML｜｜ invoke name="zoom 0 520 1280 720">`
    #      `<｜DSML｜ invoke name="click 520 340>`
    #      `<｜｜DSML｜｜ invoke name=press f>`
    m_inline = re.match(
        rf"^<{pat}\s*invoke\s+name\s*=\s*([\"']?)([A-Za-z_][A-Za-z0-9_]*)([\"']?)\s+(?!>)(.+)$",
        inner,
        re.DOTALL,
    )
    if m_inline:
        open_q, verb, close_q, rest = m_inline.groups()
        # Never flatten if `rest` actually contains nested `<...DSML... parameter ...>` sub-blocks.
        if re.search(rf"<{pat}\s*parameter\b", rest, re.IGNORECASE):
            return raw
        close_tags_re = re.compile(
            rf"(?:\s*</{pat}\s*(?:invoke|parameter|(?:function_)?calls)\s*>)+$",
            re.IGNORECASE,
        )
        had_close_dsml = bool(close_tags_re.search(rest))
        if not had_close_dsml:
            m_merged_attr = re.search(r'\bstring\s*=\s*["\'](?:true|false)["\']\s*>', rest, re.IGNORECASE)
            if m_merged_attr:
                after_gt = rest[m_merged_attr.end() :]
                return f'<｜DSML｜invoke name="{verb}"><｜DSML｜parameter name="text" string="true">{after_gt}'
        cleaned_args = close_tags_re.sub("", rest).rstrip()
        if not had_close_dsml:
            if cleaned_args.endswith(">"):
                is_html_close = bool(re.search(r"</[A-Za-z][A-Za-z0-9_-]*>$", cleaned_args))
                if not (is_html_close and (not open_q or open_q == close_q)):
                    cleaned_args = cleaned_args[:-1].rstrip()
        elif (open_q in ('"', "'") and not close_q and cleaned_args.endswith(open_q + ">")) or cleaned_args.endswith(">>"):
            cleaned_args = cleaned_args[:-1].rstrip()
        cleaned_args = close_tags_re.sub("", cleaned_args).rstrip()
        if open_q in ('"', "'") and not close_q and cleaned_args:
            q_cnt, ends_unescaped_q = _count_unescaped_quote(cleaned_args, open_q)
            if q_cnt % 2 == 1 and ends_unescaped_q:
                cleaned_args = cleaned_args[:-1].rstrip()
        return f"{verb} {cleaned_args}".strip()

    return raw


def sanitize_no_proxy_env() -> None:
    """`httpx` rejects bracketed IPv6 literals like `[::1]` in `NO_PROXY` (added by Clash/system proxies)."""
    for key in ("NO_PROXY", "no_proxy"):
        val = os.environ.get(key)
        if val and "[::1]" in val:
            os.environ[key] = ",".join(p for p in (x.strip() for x in val.split(",")) if p and p != "[::1]")


def enable_local_asr_prewarm(bridge: Any) -> None:
    """Allow on-demand local ASR prewarm once voice mode or audio input is actually used."""
    if bridge is None:
        return
    bridge._pf_voice_activated = True
    asr_objs: list[Any] = []
    if getattr(bridge, "app", None) is not None:
        rt = getattr(bridge.app.state, "runtime", None)
        if rt is not None and getattr(rt, "asr", None) is not None:
            asr_objs.append(rt.asr)
    if getattr(bridge, "session", None) is not None:
        srt = getattr(bridge.session, "runtime", None)
        if srt is not None and getattr(srt, "asr", None) is not None:
            asr_objs.append(srt.asr)
    for obj in asr_objs:
        try:
            setattr(obj, "_pf_voice_activated", True)
            inner = getattr(obj, "_local", None)
            if inner is not None:
                setattr(inner, "_pf_voice_activated", True)
        except Exception:
            pass


def _make_lazy_silero_scorer_cls(orig_scorer_cls: Any, rms_dbfs_fn: Any) -> type:
    """Build a lazy Silero scorer that prefers upstream `onnxruntime`, falls back to `sherpa_onnx.VadModel`,
    and defers all native library loading until the first audio frame is scored (0 MB at idle startup).
    """

    class _LazySileroScorer:
        def __init__(self, model_path: Path, sample_rate: int = 16000) -> None:
            self.model_path = Path(model_path)
            self.sample_rate = int(sample_rate)
            self._chunk_samples = 512 if self.sample_rate == 16000 else 256
            self._lock = threading.Lock()
            self._initialized = False
            self._backend = "uninitialized"  # "ort" | "sherpa" | "energy"
            self._ort_scorer: Any = None
            self._sherpa_vad: Any = None
            self._sherpa_ctx_len = 0
            self._sherpa_ctx: Any = None
            self._np: Any = None

        def _ensure_init_locked(self) -> None:
            if self._initialized:
                return
            self._initialized = True
            # 1) Try upstream onnxruntime scorer first when available.
            try:
                self._ort_scorer = orig_scorer_cls(self.model_path, self.sample_rate)
                self._backend = "ort"
                return
            except Exception:
                self._ort_scorer = None

            # 2) Drive bundled `silero_vad.onnx` via `sherpa_onnx.VadModel` (already in voice-pack).
            try:
                import numpy as np
                import sherpa_onnx  # type: ignore[import-not-found]

                silero_cfg = sherpa_onnx.SileroVadModelConfig(
                    model=str(self.model_path),
                    threshold=0.5,
                    min_silence_duration=0.3,
                    min_speech_duration=0.09,
                    window_size=self._chunk_samples,
                )
                vad_cfg = sherpa_onnx.VadModelConfig(
                    silero_vad=silero_cfg,
                    sample_rate=self.sample_rate,
                    num_threads=1,
                    provider="cpu",
                    debug=False,
                )
                vad_model = (
                    sherpa_onnx.VadModel.create(vad_cfg)
                    if hasattr(sherpa_onnx.VadModel, "create")
                    else sherpa_onnx.VadModel(vad_cfg)
                )
                win_size = int(vad_model.window_size())
                ctx_len = max(0, win_size - self._chunk_samples)
                self._np = np
                self._sherpa_vad = vad_model
                self._sherpa_ctx_len = ctx_len
                self._sherpa_ctx = np.zeros(ctx_len, dtype=np.float32) if ctx_len > 0 else None
                self._backend = "sherpa"
                return
            except Exception:
                self._sherpa_vad = None

            # 3) Safe fallback when neither onnxruntime nor sherpa_onnx is installed.
            self._backend = "energy"

        def reset_states(self) -> None:
            with self._lock:
                if not self._initialized:
                    return
                if self._backend == "ort" and self._ort_scorer is not None:
                    self._ort_scorer.reset_states()
                elif self._backend == "sherpa" and self._sherpa_vad is not None:
                    self._sherpa_vad.reset()
                    if self._sherpa_ctx_len > 0 and self._np is not None:
                        self._sherpa_ctx = self._np.zeros(self._sherpa_ctx_len, dtype=self._np.float32)

        def score(self, pcm16_window: bytes) -> float:
            with self._lock:
                self._ensure_init_locked()
                if self._backend == "ort" and self._ort_scorer is not None:
                    return float(self._ort_scorer.score(pcm16_window))
                if self._backend == "sherpa" and self._sherpa_vad is not None and self._np is not None:
                    np = self._np
                    wav = np.frombuffer(pcm16_window, dtype=np.int16).astype(np.float32) / 32768.0
                    if self._sherpa_ctx_len > 0:
                        if self._sherpa_ctx is None or len(self._sherpa_ctx) != self._sherpa_ctx_len:
                            self._sherpa_ctx = np.zeros(self._sherpa_ctx_len, dtype=np.float32)
                        inp = np.concatenate([self._sherpa_ctx, wav])
                        self._sherpa_ctx = wav[-self._sherpa_ctx_len :].copy()
                    else:
                        inp = wav
                    return 1.0 if bool(self._sherpa_vad.is_speech(inp)) else 0.0
                return 1.0 if float(rms_dbfs_fn(pcm16_window)) >= _FALLBACK_ENERGY_DBFS else 0.0

    return _LazySileroScorer


def _wrap_bounded_vad_feed(orig_feed: Any, vad_event_cls: Any) -> Any:
    """Wrap `EnergyVAD.feed` / `SileroVAD.feed` to cap utterance length, pre-roll, and partial ASR window."""

    def _bounded_feed(self_vad: Any, pcm16: bytes) -> list[Any]:
        if len(pcm16) < 2:
            return []
        bytes_per_ms = float(getattr(self_vad, "_bytes_per_ms", 32.0) or 32.0)
        # Process large buffers in <= 1s slices so even a single oversized feed respects MAX_VAD_UTTERANCE_MS.
        step_bytes = max(640, int(round(bytes_per_ms * 1000.0)))
        step_bytes -= step_bytes % 2
        all_events: list[Any] = []
        even_len = len(pcm16) - (len(pcm16) % 2)
        for off in range(0, even_len, step_bytes):
            chunk = pcm16[off : min(even_len, off + step_bytes)]
            raw_events = orig_feed(self_vad, chunk)
            for ev in raw_events:
                if getattr(ev, "kind", "") == "speech_partial" and float(getattr(ev, "duration_ms", 0.0)) > MAX_VAD_PARTIAL_MS:
                    continue
                all_events.append(ev)

            pre_roll = getattr(self_vad, "_pre_roll", None)
            if isinstance(pre_roll, bytearray):
                max_pre_bytes = max(640, int(round(bytes_per_ms * MAX_VAD_PRE_ROLL_MS)))
                max_pre_bytes -= max_pre_bytes % 2
                if len(pre_roll) > max_pre_bytes:
                    del pre_roll[: len(pre_roll) - max_pre_bytes]

            if getattr(self_vad, "_in_speech", False):
                utt = getattr(self_vad, "_utterance", None)
                if isinstance(utt, bytearray) and len(utt) > 0:
                    total_ms = len(utt) / bytes_per_ms
                    if total_ms >= MAX_VAD_UTTERANCE_MS:
                        full = bytes(utt)
                        self_vad.reset()
                        all_events.append(vad_event_cls("speech_end", full, total_ms))
        return all_events

    return _bounded_feed


class RuntimeGuardsPlugin(BridgePlugin):
    name = "runtime_guards"

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        sanitize_no_proxy_env()

        import skydive_agent.actions.parser as parser_mod
        import skydive_agent.agent.runtime as runtime_mod
        import skydive_agent.audio.asr as asr_mod
        import skydive_agent.audio.vad as vad_mod
        import skydive_agent.context.memory as memory_mod
        import skydive_agent.llm.client as client_mod

        # 0a. Strict model-ID matching for `/v1/models` max_model_len detection (never grab another model's limit).
        orig_detect_len = getattr(client_mod.UnifiedDualModeLLM, "detect_max_model_len", None)
        if callable(orig_detect_len) and not getattr(orig_detect_len, "_pf_ctx_detect_wrapped", False):
            async def _strict_detect_max_model_len(self_llm: Any) -> int | None:
                return await detect_strict_endpoint_max_model_len(self_llm)

            setattr(_strict_detect_max_model_len, "_pf_ctx_detect_wrapped", True)
            client_mod.UnifiedDualModeLLM.detect_max_model_len = _strict_detect_max_model_len

        # 0b. Remember server limit separately from configured max_tokens & honor 400-overflow cap.
        orig_set_srv_len = getattr(memory_mod.SharedKVCacheMemory32K, "set_server_max_model_len", None)
        if callable(orig_set_srv_len) and not getattr(orig_set_srv_len, "_pf_set_srv_len_wrapped", False):
            def _patched_set_server_max_model_len(self_mem: Any, server_max_len: int | None) -> int:
                srv = (
                    int(server_max_len)
                    if (isinstance(server_max_len, int) and not isinstance(server_max_len, bool) and server_max_len >= 4096)
                    else None
                )
                self_mem._pf_server_max_len = srv
                cfg_max = max(
                    4096,
                    int(getattr(getattr(self_mem, "cfg", None), "max_tokens", DEFAULT_CONTEXT_MAX_TOKENS) or DEFAULT_CONTEXT_MAX_TOKENS),
                )
                eff = min(cfg_max, srv) if srv is not None else cfg_max
                ovf = getattr(self_mem, "_pf_overflow_max_tokens", None)
                if isinstance(ovf, int) and not isinstance(ovf, bool) and ovf >= 4096:
                    eff = min(eff, ovf)
                self_mem._effective_max_tokens = eff
                return eff

            setattr(_patched_set_server_max_model_len, "_pf_set_srv_len_wrapped", True)
            memory_mod.SharedKVCacheMemory32K.set_server_max_model_len = _patched_set_server_max_model_len

        # 1. Strip stray DSML `string="true"` attributes and recover malformed/unclosed-quote DSML calls.
        dsml_pat = getattr(parser_mod, "_DSML", _DEFAULT_DSML_PAT)
        orig_clean_line = getattr(parser_mod, "_clean_line", None)
        if callable(orig_clean_line) and not getattr(orig_clean_line, "_pf_dsml_wrapped", False):
            dsml_inline_attr_re = re.compile(
                r'^([A-Za-z_]+\s+)(?:(?:name|key)\s*=\s*["\'][^"\']*["\']\s+)?string\s*=\s*["\'](?:true|false)["\']\s*>\s*',
                re.IGNORECASE,
            )

            def _patched_clean_line(raw: str) -> str:
                norm_raw = normalize_malformed_dsml_line(raw, dsml_pat=dsml_pat)
                cleaned = orig_clean_line(norm_raw)
                if cleaned and "string=" in cleaned.lower():
                    cleaned = dsml_inline_attr_re.sub(r"\1", cleaned)
                return cleaned

            setattr(_patched_clean_line, "_pf_dsml_wrapped", True)
            parser_mod._clean_line = _patched_clean_line

        orig_consume_line = getattr(parser_mod.LineActionParser, "_consume_line", None)
        if callable(orig_consume_line) and not getattr(orig_consume_line, "_pf_dsml_wrapped", False):
            param_open_re = re.compile(rf"<{dsml_pat}\s*parameter\b", re.IGNORECASE)
            param_close_re = re.compile(rf"</{dsml_pat}\s*parameter\s*>", re.IGNORECASE)
            invoke_close_re = re.compile(rf"</{dsml_pat}\s*invoke\s*>", re.IGNORECASE)

            def _patched_consume_line(self_p: Any, line: str) -> list[Any]:
                if self_p._dsml_verb is not None and self_p._dsml_body:
                    joined_body = "\n".join(self_p._dsml_body)
                    if len(param_open_re.findall(joined_body)) > len(param_close_re.findall(joined_body)):
                        if not param_close_re.search(line) and not invoke_close_re.search(line):
                            self_p._dsml_body.append(line)
                            return []
                        return orig_consume_line(self_p, line)
                norm_line = normalize_malformed_dsml_line(line, dsml_pat=dsml_pat)
                if norm_line != line and self_p._dsml_verb is not None and not norm_line.lstrip().startswith("<"):
                    self_p._dsml_verb = None
                    self_p._dsml_body.clear()
                return orig_consume_line(self_p, norm_line)

            setattr(_patched_consume_line, "_pf_dsml_wrapped", True)
            parser_mod.LineActionParser._consume_line = _patched_consume_line

        # 2. Guard `SkyDiveRuntime._run_goal` against step-1 opening-say premature exit & silent max_steps.
        orig_run_goal = runtime_mod.SkyDiveRuntime._run_goal

        async def _patched_run_goal(self_rt: Any, goal: str, *args: Any, **kwargs: Any) -> dict[str, Any]:
            if kwargs.get("early_partial") or kwargs.get("proactive_watch"):
                t_orig_rt_llm = getattr(self_rt, "llm", None)
                t_orig_ref = getattr(self_rt, "reflector", None)
                t_orig_ref_llm = getattr(t_orig_ref, "llm", None) if t_orig_ref is not None else None
                t_guard = (
                    _ContextOverflowGuardLLMProxy(t_orig_rt_llm, self_rt)
                    if (t_orig_rt_llm is not None and not isinstance(t_orig_rt_llm, _ContextOverflowGuardLLMProxy))
                    else None
                )
                t_ref_guard = (
                    t_guard
                    if (t_guard is not None and t_orig_ref_llm is t_orig_rt_llm)
                    else (
                        _ContextOverflowGuardLLMProxy(t_orig_ref_llm, self_rt)
                        if (t_orig_ref_llm is not None and not isinstance(t_orig_ref_llm, _ContextOverflowGuardLLMProxy))
                        else None
                    )
                )
                if t_guard is not None:
                    self_rt.llm = t_guard
                if t_ref_guard is not None and t_orig_ref is not None:
                    t_orig_ref.llm = t_ref_guard
                try:
                    return await orig_run_goal(self_rt, goal, *args, **kwargs)
                finally:
                    if t_guard is not None and getattr(self_rt, "llm", None) is t_guard:
                        self_rt.llm = object.__getattribute__(t_guard, "_inner")
                    if (
                        t_ref_guard is not None
                        and t_orig_ref is not None
                        and getattr(t_orig_ref, "llm", None) is t_ref_guard
                    ):
                        t_orig_ref.llm = object.__getattribute__(t_ref_guard, "_inner")

            reconcile_runtime_context_window(self_rt)

            held_completed: list[tuple[tuple[Any, ...], dict[str, Any]]] = []
            held_errors: list[tuple[tuple[Any, ...], dict[str, Any]]] = []
            orig_rt_emit = self_rt._emit

            async def _intercept_emit(ev_type: str, *e_args: Any, **e_kwargs: Any) -> None:
                if ev_type == "task.completed":
                    held_completed.append((e_args, e_kwargs))
                    return
                if ev_type == "error":
                    held_errors.append((e_args, e_kwargs))
                    return
                await orig_rt_emit(ev_type, *e_args, **e_kwargs)

            orig_rt_llm = getattr(self_rt, "llm", None)
            orig_ref = getattr(self_rt, "reflector", None)
            orig_ref_llm = getattr(orig_ref, "llm", None) if orig_ref is not None else None
            guard_llm = (
                _ContextOverflowGuardLLMProxy(orig_rt_llm, self_rt)
                if (orig_rt_llm is not None and not isinstance(orig_rt_llm, _ContextOverflowGuardLLMProxy))
                else None
            )
            ref_guard_llm = (
                guard_llm
                if (guard_llm is not None and orig_ref_llm is orig_rt_llm)
                else (
                    _ContextOverflowGuardLLMProxy(orig_ref_llm, self_rt)
                    if (orig_ref_llm is not None and not isinstance(orig_ref_llm, _ContextOverflowGuardLLMProxy))
                    else None
                )
            )
            turns_before_run = len(getattr(getattr(self_rt, "memory", None), "_turns", []) or [])

            self_rt._emit = _intercept_emit
            if guard_llm is not None:
                self_rt.llm = guard_llm
            if ref_guard_llm is not None and orig_ref is not None:
                orig_ref.llm = ref_guard_llm
            try:
                res = await orig_run_goal(self_rt, goal, *args, **kwargs)
            finally:
                self_rt._emit = orig_rt_emit
                if guard_llm is not None and getattr(self_rt, "llm", None) is guard_llm:
                    self_rt.llm = object.__getattribute__(guard_llm, "_inner")
                if ref_guard_llm is not None and orig_ref is not None and getattr(orig_ref, "llm", None) is ref_guard_llm:
                    orig_ref.llm = object.__getattribute__(ref_guard_llm, "_inner")

            # Outer zero-side-effect fallback: never replay `orig_run_goal` once any GUI/bash action ran.
            if res.get("status") == "error" and not self_rt._cancel_event.is_set():
                err_text = str(res.get("error") or "")
                is_ovf, parsed_limit = _is_context_overflow_error(err_text)
                if is_ovf:
                    steps_so_far = res.get("steps") or []
                    had_executed_side_effect = any(
                        str(a.get("verb") or "").lower() not in ("", "noop", "wait")
                        for s_item in steps_so_far
                        if isinstance(s_item, dict)
                        for a in (s_item.get("actions") or [])
                        if isinstance(a, dict)
                    )
                    if not had_executed_side_effect:
                        mem_turns = getattr(getattr(self_rt, "memory", None), "_turns", []) or []
                        for t in mem_turns[turns_before_run:]:
                            t_tag = str(getattr(t, "tag", "") or "")
                            if t_tag.startswith("fast_interrupted_step_"):
                                t_txt = str(getattr(t, "text", "") or "")
                                if any(
                                    ln.strip() and not ln.strip().startswith("#")
                                    for ln in t_txt.splitlines()
                                ):
                                    had_executed_side_effect = True
                                    break
                    shrunk = _shrink_memory_on_context_overflow(self_rt.memory, parsed_limit)
                    if shrunk and not had_executed_side_effect:
                        held_completed.clear()
                        held_errors.clear()
                        self_rt._emit = _intercept_emit
                        if guard_llm is not None:
                            self_rt.llm = guard_llm
                        if ref_guard_llm is not None and orig_ref is not None:
                            orig_ref.llm = ref_guard_llm
                        try:
                            res = await orig_run_goal(self_rt, goal, *args, **kwargs)
                        finally:
                            self_rt._emit = orig_rt_emit
                            if guard_llm is not None and getattr(self_rt, "llm", None) is guard_llm:
                                self_rt.llm = object.__getattribute__(guard_llm, "_inner")
                            if (
                                ref_guard_llm is not None
                                and orig_ref is not None
                                and getattr(orig_ref, "llm", None) is ref_guard_llm
                            ):
                                orig_ref.llm = object.__getattribute__(ref_guard_llm, "_inner")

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
                    held_errors.clear()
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

            for e_args, e_kwargs in held_errors:
                await orig_rt_emit("error", *e_args, **e_kwargs)
            for e_args, e_kwargs in held_completed:
                await orig_rt_emit("task.completed", *e_args, **e_kwargs)
            return res

        runtime_mod.SkyDiveRuntime._run_goal = _patched_run_goal

        # 3. Lazy neural Silero VAD scorer (uses bundled `sherpa_onnx.VadModel` when Python `onnxruntime` is absent).
        orig_silero_scorer = getattr(vad_mod, "_SileroOnnxScorer", None)
        if orig_silero_scorer is not None and not getattr(orig_silero_scorer, "_pf_lazy_wrapped", False):
            lazy_cls = _make_lazy_silero_scorer_cls(orig_silero_scorer, vad_mod.rms_dbfs)
            setattr(lazy_cls, "_pf_lazy_wrapped", True)
            vad_mod._SileroOnnxScorer = lazy_cls

        # 4. Hard cap on VAD utterance duration & partial emission to prevent unbounded accumulation.
        if not getattr(vad_mod.SileroVAD.feed, "_pf_bounded", False):
            bounded_silero_feed = _wrap_bounded_vad_feed(vad_mod.SileroVAD.feed, vad_mod.VADEvent)
            setattr(bounded_silero_feed, "_pf_bounded", True)
            vad_mod.SileroVAD.feed = bounded_silero_feed

        if not getattr(vad_mod.EnergyVAD.feed, "_pf_bounded", False):
            bounded_energy_feed = _wrap_bounded_vad_feed(vad_mod.EnergyVAD.feed, vad_mod.VADEvent)
            setattr(bounded_energy_feed, "_pf_bounded", True)
            vad_mod.EnergyVAD.feed = bounded_energy_feed

        # 5. Defer local SenseVoice-Small prewarm until voice mode is actually used (saves ~1.1 GB on idle/text sessions).
        orig_dyn_prewarm = asr_mod.DynamicASR.prewarm
        if not getattr(orig_dyn_prewarm, "_pf_lazy_prewarm", False):
            async def _lazy_dyn_prewarm(self_asr: Any) -> None:
                if not getattr(self_asr, "_pf_voice_activated", False):
                    return
                await orig_dyn_prewarm(self_asr)

            setattr(_lazy_dyn_prewarm, "_pf_lazy_prewarm", True)
            asr_mod.DynamicASR.prewarm = _lazy_dyn_prewarm

        orig_local_prewarm = asr_mod.LocalSenseVoiceASR.prewarm
        if not getattr(orig_local_prewarm, "_pf_lazy_prewarm", False):
            async def _lazy_local_prewarm(self_asr: Any) -> None:
                if not getattr(self_asr, "_pf_voice_activated", False):
                    return
                await orig_local_prewarm(self_asr)

            setattr(_lazy_local_prewarm, "_pf_lazy_prewarm", True)
            asr_mod.LocalSenseVoiceASR.prewarm = _lazy_local_prewarm

        # 6. Hard audio duration cap in `LocalSenseVoiceASR._transcribe_sync` to guarantee bounded O(T^2) memory & CPU.
        orig_transcribe_sync = asr_mod.LocalSenseVoiceASR._transcribe_sync
        if not getattr(orig_transcribe_sync, "_pf_clamped", False):
            def _clamped_transcribe_sync(self_asr: Any, pcm: bytes, rate: int) -> str:
                eff_rate = max(8000, int(rate or 16000))
                max_bytes = int(round(eff_rate * 2 * MAX_LOCAL_ASR_SECONDS))
                max_bytes -= max_bytes % 2
                if len(pcm) > max_bytes:
                    orig_s = len(pcm) / float(eff_rate * 2)
                    pcm = pcm[-max_bytes:]
                    print(
                        f"[ASR] Clamped oversized local audio buffer ({orig_s:.1f}s -> {MAX_LOCAL_ASR_SECONDS:.0f}s) "
                        "to bound SenseVoice memory/CPU.",
                        flush=True,
                    )
                return orig_transcribe_sync(self_asr, pcm, rate)

            setattr(_clamped_transcribe_sync, "_pf_clamped", True)
            asr_mod.LocalSenseVoiceASR._transcribe_sync = _clamped_transcribe_sync

    def on_bridge_init(self, bridge: Any) -> None:
        sanitize_no_proxy_env()
        if not hasattr(bridge, "max_steps_per_task"):
            bridge.max_steps_per_task = 160
        if not hasattr(bridge, "context_max_tokens"):
            bridge.context_max_tokens = DEFAULT_CONTEXT_MAX_TOKENS
        bridge._pf_voice_activated = False

    async def on_client_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        raw_text: str,
    ) -> bool:
        if etype in ("live.start", "input.audio.end"):
            enable_local_asr_prewarm(bridge)
        return False

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        def _iter_runtimes() -> list[Any]:
            out: list[Any] = []
            seen: set[int] = set()
            if bridge.app is not None:
                rt = bridge.app.state.runtime
                sessions = bridge.app.state.sessions
                for r in (rt, *sessions._sessions.values(), *(s.runtime for s in sessions._app_sessions.values())):
                    if r is not None and id(r) not in seen:
                        seen.add(id(r))
                        out.append(r)
            if bridge.session is not None and bridge.session.runtime is not None:
                r = bridge.session.runtime
                if id(r) not in seen:
                    seen.add(id(r))
                    out.append(r)
            return out

        raw_steps = pf_cfg.get("max_steps_per_task")
        if isinstance(raw_steps, int) and not isinstance(raw_steps, bool):
            bridge.max_steps_per_task = max(10, min(1000, int(raw_steps)))
            for r in _iter_runtimes():
                r.cfg.agent.max_steps_per_task = bridge.max_steps_per_task

        raw_ctx = pf_cfg.get("context_max_tokens")
        has_raw_ctx = isinstance(raw_ctx, int) and not isinstance(raw_ctx, bool)
        if has_raw_ctx:
            bridge.context_max_tokens = _clamp_context_max_tokens(raw_ctx)
        for r in _iter_runtimes():
            if has_raw_ctx:
                clamped_ctx = bridge.context_max_tokens
                if hasattr(r.cfg, "context") and hasattr(r.cfg.context, "max_tokens"):
                    r.cfg.context.max_tokens = clamped_ctx
                if getattr(r, "memory", None) is not None and getattr(r.memory, "cfg", None) is not None:
                    r.memory.cfg.max_tokens = clamped_ctx
            reconcile_runtime_context_window(r, clear_overflow_cap=has_raw_ctx)
            if has_raw_ctx and getattr(r, "memory", None) is not None:
                try:
                    r.memory._maybe_block_evict()
                except Exception:
                    pass

    def export_config(self, bridge: Any) -> dict[str, Any]:
        return {
            "max_steps_per_task": int(getattr(bridge, "max_steps_per_task", 160)),
            "context_max_tokens": _clamp_context_max_tokens(
                getattr(bridge, "context_max_tokens", DEFAULT_CONTEXT_MAX_TOKENS)
            ),
        }
