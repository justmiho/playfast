"""Unified Multi-Protocol & Thinking-Dialect LLM Adapter (`llm_dialect.py`).

Strictly OS-agnostic (`docs/miniskydive-upstream-sync.md` §一.2): provides a pi-ai / DSH
equivalent unified wire adapter so both the Fast (Action) slot and Slow (Planning) slot
can freely configure any model, wire protocol, and thinking effort without modifying
`third_party/miniskydive`.

Supported wire protocols (`protocol`):
  - `"deepseek"` / `"openai_completions"`: `POST {base}/chat/completions`
  - `"openai_responses"`: `POST {base}/responses`
  - `"anthropic_messages"`: `POST {base}/messages`

Supported thinking dialects (`thinking_format`, auto-detected by model fingerprint even
behind custom relays like OneAPI / NewAPI / aihub):
  - `"auto"`: deterministic fingerprint lookup across DeepSeek, Qwen/DashScope, Zhipu GLM,
    Moonshot Kimi, Volcengine Ark/Doubao, MiniMax, OpenAI, Anthropic Claude, Google Gemini,
    and local vLLM / SGLang endpoints.
  - `"openai"`: flat top-level `reasoning_effort` (`"none"` / `"minimal"` / `"low"` / ...)
  - `"deepseek"`: `thinking: {"type": "enabled" | "disabled"}` + `reasoning_effort`
  - `"qwen"`: top-level `enable_thinking: bool` + `reasoning_effort`
  - `"zai"`: `thinking: {"type": "enabled", "clear_thinking": false}` / `{"type": "disabled"}`
  - `"volcengine"`: `thinking: {"type": "enabled" | "disabled"}` + Ark `reasoning_effort` rules
  - `"vllm"`: `chat_template_kwargs: {"enable_thinking": bool, ...}`
  - `"none"`: pure non-thinking model (never injects thinking parameters)
"""
from __future__ import annotations

import ipaddress
import json
import re
from dataclasses import dataclass
from typing import Any
from urllib.parse import urlparse

CANONICAL_PROTOCOLS = (
    "deepseek",
    "openai_responses",
    "anthropic_messages",
    "openai_realtime",
    "gemini_live",
)

CANONICAL_THINKING_FORMATS = (
    "auto",
    "openai",
    "deepseek",
    "qwen",
    "zai",
    "volcengine",
    "vllm",
    "none",
)

CANONICAL_REASONING_EFFORTS = (
    "disabled",
    "default",
    "minimal",
    "low",
    "medium",
    "high",
    "max",
)

# Minimum output token floors when thinking is active so CoT never starves action/JSON tokens.
_FAST_THINKING_TOKEN_FLOORS: dict[str, int] = {
    "minimal": 1024,
    "low": 1536,
    "medium": 2560,
    "high": 4096,
    "max": 6144,
    "default": 2048,
}

_REFLECT_THINKING_TOKEN_FLOORS: dict[str, int] = {
    "minimal": 1536,
    "low": 2048,
    "medium": 3072,
    "high": 4096,
    "max": 6144,
    "default": 2560,
}

_ANTHROPIC_BUDGET_TOKENS: dict[str, int] = {
    "minimal": 1024,
    "low": 1536,
    "medium": 4096,
    "high": 8192,
    "max": 16384,
    "default": 2048,
}


def normalize_protocol(raw: Any) -> str:
    val = str(raw or "").strip().lower().replace("-", "_")
    if val in ("openai_realtime", "realtime"):
        return "openai_realtime"
    if val == "gemini_live":
        return "gemini_live"
    if val in ("openai_responses", "responses"):
        return "openai_responses"
    if val in ("anthropic_messages", "anthropic", "claude_messages"):
        return "anthropic_messages"
    return "deepseek"


def normalize_thinking_format(raw: Any) -> str:
    val = str(raw or "").strip().lower().replace("-", "_")
    if val in ("openai", "deepseek", "qwen", "zai", "volcengine", "vllm", "none"):
        return val
    if val in ("glm", "zhipu"):
        return "zai"
    if val in ("dashscope", "bailian", "qianwen"):
        return "qwen"
    if val in ("ark", "doubao"):
        return "volcengine"
    if val in ("chat_template", "qwen_chat_template", "sglang", "local_vllm"):
        return "vllm"
    if val in ("off", "disabled", "false"):
        return "none"
    return "auto"


def normalize_reasoning_effort(raw: Any, fallback: str = "low") -> str:
    val = str(raw or "").strip().lower()
    if val in ("off", "none", "disable", "disabled", "false"):
        return "disabled"
    if val in ("default", "auto"):
        return "default"
    if val in ("min", "minimal"):
        return "minimal"
    if val == "low":
        return "low"
    if val in ("med", "medium"):
        return "medium"
    if val == "high":
        return "high"
    if val in ("max", "xhigh", "ultra"):
        return "max"
    return fallback if fallback in CANONICAL_REASONING_EFFORTS else "low"


def normalize_fast_reasoning_effort(raw: Any) -> str:
    return normalize_reasoning_effort(raw, fallback="disabled")


def normalize_slow_reasoning_effort(raw: Any) -> str:
    return normalize_reasoning_effort(raw, fallback="low")


def is_local_or_lan_url(base_url: str) -> bool:
    u = (base_url or "").strip()
    if not u:
        return False
    try:
        host = (urlparse(u).hostname or "").strip().lower()
    except ValueError:
        return False
    if not host:
        return False
    if host in ("localhost", "::1", "0.0.0.0") or host.endswith((".local", ".lan", ".localhost")):
        return True
    try:
        ip = ipaddress.ip_address(host)
        return ip.is_loopback or ip.is_private or ip.is_link_local
    except ValueError:
        return False


def _strip_model_prefix(model: str) -> str:
    m = (model or "").strip().lower()
    if "/" in m:
        m = m.rsplit("/", 1)[-1]
    return m


def _is_proprietary_cloud_only_model(stripped_lower_model: str) -> bool:
    """Return True for closed cloud-only model IDs that are never hosted directly in vLLM.

    When `base_url` is `127.0.0.1` or a LAN IP (e.g. local OneAPI / NewAPI / LiteLLM gateway),
    these models must use their native vendor dialect rather than vLLM `chat_template_kwargs`.
    """
    m = stripped_lower_model
    if not m:
        return False
    if m.startswith(("gpt-3.5", "gpt-4", "gpt-5", "gpt-6", "o1", "o3", "o4", "chatgpt-")):
        return True
    return any(
        k in m
        for k in (
            "claude-",
            "opus-4",
            "opus-5",
            "sonnet-4",
            "sonnet-5",
            "gemini-",
            "glm-5.3",
            "glm-5.4",
            "kimi-k3",
            "minimax-m3.1",
            "minimax-m4",
        )
    )


@dataclass(frozen=True)
class ModelThinkingSpec:
    protocol: str  # "openai_completions" | "openai_responses" | "anthropic_messages"
    thinking_format: str  # "openai" | "deepseek" | "qwen" | "zai" | "volcengine" | "vllm" | "claude_adaptive" | "claude_budget" | "none"
    supports_thinking: bool
    supports_disable: bool
    supports_effort: bool
    supported_efforts: tuple[str, ...]
    effort_wire_map: dict[str, str]
    disable_wire_effort: str | None = None
    min_enabled_effort: str = "low"
    use_max_completion_tokens: bool = False
    requires_reasoning_content: bool = False
    omit_max_tokens_when_none: bool = False  # Works around GPT-5.4 Chat Completions `none + max_completion_tokens` bug


def _wire_protocol_from_channel(protocol: str, base_url: str) -> str:
    norm = normalize_protocol(protocol)
    u_low = (base_url or "").strip().lower().rstrip("/")
    if norm == "openai_responses" or u_low.endswith("/responses"):
        return "openai_responses"
    if norm == "anthropic_messages" or u_low.endswith("/messages"):
        return "anthropic_messages"
    return "openai_completions"


def infer_model_thinking_spec(
    model: str,
    base_url: str = "",
    *,
    protocol: str = "deepseek",
    thinking_format: str = "auto",
    raw_dialect_hint: str = "",
) -> ModelThinkingSpec:
    """Resolve exact wire protocol, thinking dialect, and legal effort map for `(model, base_url)`."""
    wire_proto = _wire_protocol_from_channel(protocol, base_url)
    tf = normalize_thinking_format(thinking_format)
    m_raw = (model or "").strip().lower()
    m = _strip_model_prefix(m_raw)
    u_low = (base_url or "").strip().lower()
    d_hint = (raw_dialect_hint or "").strip().lower()
    is_local = is_local_or_lan_url(base_url)
    is_openai_official = "api.openai.com" in u_low

    if tf == "none":
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="none",
            supports_thinking=False,
            supports_disable=True,
            supports_effort=False,
            supported_efforts=(),
            effort_wire_map={},
        )

    std_map = {"minimal": "minimal", "low": "low", "medium": "medium", "high": "high", "max": "high"}
    ds_map = {"minimal": "low", "low": "low", "medium": "high", "high": "high", "max": "max"}
    qwen_map = {"minimal": "low", "low": "low", "medium": "medium", "high": "high", "max": "high"}
    oa_xhigh_map = {"minimal": "low", "low": "low", "medium": "medium", "high": "high", "max": "xhigh"}

    # Explicit user override on thinking_format (when protocol is openai_completions)
    if tf != "auto" and wire_proto == "openai_completions":
        if tf == "vllm":
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="vllm",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=True,
                supported_efforts=("disabled", "default", "low", "medium", "high", "max"),
                effort_wire_map=qwen_map if "qwen" in m else ds_map if "deepseek" in m else std_map,
            )
        if tf == "deepseek":
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="deepseek",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=True,
                supported_efforts=("disabled", "default", "low", "high", "max"),
                effort_wire_map=ds_map,
            )
        if tf == "qwen":
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="qwen",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=True,
                supported_efforts=("disabled", "default", "low", "medium", "high"),
                effort_wire_map=qwen_map,
            )
        if tf == "zai":
            forced_glm = any(k in m for k in ("glm-5.3", "glm-5.4", "glm-z1"))
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="openai" if forced_glm else "zai",
                supports_thinking=True,
                supports_disable=not forced_glm,
                supports_effort=True,
                supported_efforts=("default", "low", "high", "max")
                if forced_glm
                else ("disabled", "default", "low", "medium", "high", "max"),
                effort_wire_map=ds_map if forced_glm else qwen_map,
                min_enabled_effort="low",
            )
        if tf == "volcengine":
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="volcengine",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=True,
                supported_efforts=("disabled", "default", "low", "medium", "high"),
                effort_wire_map={"minimal": "low", "low": "low", "medium": "medium", "high": "high", "max": "high"},
                disable_wire_effort="minimal",
            )
        if tf == "openai":
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="openai",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=True,
                supported_efforts=("disabled", "default", "minimal", "low", "medium", "high", "max"),
                effort_wire_map=oa_xhigh_map,
                disable_wire_effort="none",
                use_max_completion_tokens=is_openai_official,
            )

    # Native Anthropic Messages protocol
    if wire_proto == "anthropic_messages":
        is_non_think_claude = any(k in m for k in ("claude-3-5", "claude-3-haiku", "claude-3-opus", "claude-3-sonnet", "claude-2"))
        if is_non_think_claude:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        is_adaptive = any(
            k in m
            for k in (
                "claude-5",
                "claude-opus-5",
                "claude-sonnet-5",
                "claude-fable",
                "opus-5",
                "sonnet-5",
                "minimax-m3.1",
                "minimax-m4",
            )
        )
        if is_adaptive:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="claude_adaptive",
                supports_thinking=True,
                supports_disable=False,
                supports_effort=True,
                supported_efforts=("default", "low", "medium", "high", "max"),
                effort_wire_map={"minimal": "low", "low": "low", "medium": "medium", "high": "high", "max": "max"},
                min_enabled_effort="low",
            )
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="claude_budget",
            supports_thinking=True,
            supports_disable=True,
            supports_effort=True,
            supported_efforts=("disabled", "default", "low", "medium", "high", "max"),
            effort_wire_map={"minimal": "low", "low": "low", "medium": "medium", "high": "high", "max": "max"},
        )

    # Native OpenAI Responses protocol (`/v1/responses`)
    if wire_proto == "openai_responses":
        if any(m.startswith(p) for p in ("gpt-4o", "gpt-4.1", "gpt-4-turbo", "gpt-3.5")):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        is_forced_oa = any(m.startswith(p) for p in ("o1", "o3", "o4", "gpt-6"))
        is_orig_gpt5 = m in ("gpt-5", "gpt-5-mini", "gpt-5-nano") or m.startswith(("gpt-5-2025", "gpt-5-mini-2025"))
        dis_val = None if is_forced_oa else ("minimal" if is_orig_gpt5 else "none")
        effs = (
            ("default", "low", "medium", "high", "max")
            if is_forced_oa
            else ("disabled", "default", "minimal", "low", "medium", "high", "max")
        )
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="openai",
            supports_thinking=True,
            supports_disable=not is_forced_oa,
            supports_effort=True,
            supported_efforts=effs,
            effort_wire_map=oa_xhigh_map,
            disable_wire_effort=dis_val,
            min_enabled_effort="low",
        )

    # `openai_completions` (`/v1/chat/completions`) Auto-Detection by Model & Host Fingerprint

    # 0. Local self-hosted vLLM / SGLang server (`127.0.0.1` / LAN) unless explicit cloud dialect
    #    or a known closed cloud-only proprietary model forwarded via a local API gateway.
    if is_local and d_hint not in ("openai", "gemini") and not _is_proprietary_cloud_only_model(m):
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="vllm",
            supports_thinking=True,
            supports_disable=True,
            supports_effort=True,
            supported_efforts=("disabled", "default", "low", "medium", "high", "max"),
            effort_wire_map=qwen_map if "qwen" in m else ds_map if "deepseek" in m else std_map,
        )

    # 1. DeepSeek family (`deepseek-flash`, `tencent-deepseek-v4.1-flash-*`, `deepseek-v4`, `deepseek-v3`, `deepseek-r1`)
    if "deepseek" in m or "api.deepseek.com" in u_low:
        is_pure_r1 = ("deepseek-r1" in m or "deepseek-reasoner" in m) and "v4" not in m and "flash" not in m
        if is_pure_r1:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="deepseek",
                supports_thinking=True,
                supports_disable=False,
                supports_effort=True,
                supported_efforts=("default", "low", "high", "max"),
                effort_wire_map=ds_map,
                min_enabled_effort="low",
            )
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="deepseek",
            supports_thinking=True,
            supports_disable=True,
            supports_effort=True,
            supported_efforts=("disabled", "default", "low", "high", "max"),
            effort_wire_map=ds_map,
        )

    # 2. Alibaba Qwen / Bailian DashScope family
    if "qwen" in m or "qwq" in m or "qvq" in m or "dashscope.aliyuncs.com" in u_low or "qianwenaiapi.com" in u_low:
        if "qwq" in m or "qvq" in m or "thinking" in m:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="qwen",
                supports_thinking=True,
                supports_disable=False,
                supports_effort=True,
                supported_efforts=("default", "low", "medium", "high"),
                effort_wire_map=qwen_map,
                min_enabled_effort="low",
            )
        # Legacy non-thinking Qwen2 / Qwen2.5 VL models
        if any(m.startswith(p) for p in ("qwen2-", "qwen2.5-", "qwen-vl-plus", "qwen-vl-max")):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="qwen",
            supports_thinking=True,
            supports_disable=True,
            supports_effort=True,
            supported_efforts=("disabled", "default", "low", "medium", "high"),
            effort_wire_map=qwen_map,
        )

    # 3. Zhipu GLM / Z.AI family (`glm-5.3+` forced thinking vs `glm-4.5~5.2` hybrid vs `glm-4v` non-thinking)
    if "glm" in m or "bigmodel.cn" in u_low or "api.z.ai" in u_low:
        if any(m.startswith(p) for p in ("glm-4v", "glm-4-flash", "glm-4-air", "glm-4-plus", "glm-4-long", "glm-3")):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        is_forced_glm = any(k in m for k in ("glm-5.3", "glm-5.4", "glm-z1"))
        if is_forced_glm:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="openai",
                supports_thinking=True,
                supports_disable=False,
                supports_effort=True,
                supported_efforts=("default", "low", "high", "max"),
                effort_wire_map=ds_map,
                min_enabled_effort="low",
            )
        supports_eff = any(k in m for k in ("glm-5.2", "glm-5.1", "glm-5"))
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="zai",
            supports_thinking=True,
            supports_disable=True,
            supports_effort=supports_eff,
            supported_efforts=("disabled", "default", "low", "medium", "high")
            if supports_eff
            else ("disabled", "default"),
            effort_wire_map=qwen_map,
        )

    # 4. Moonshot Kimi family (`kimi-k2.5/k2.6` vs `kimi-k2.7/k3` forced thinking vs `moonshot-v1` non-thinking)
    if "kimi" in m or "moonshot" in m or d_hint == "kimi" or any(
        h in u_low for h in ("api.kimi.com", "api.kimi.ai", "api.moonshot.cn", "api.moonshot.ai")
    ):
        if m.startswith("moonshot-v1"):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        if any(k in m for k in ("kimi-k2.5", "kimi-k2.6")):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="deepseek",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=("disabled", "default"),
                effort_wire_map={},
            )
        if "kimi-k2.7" in m:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="deepseek",
                supports_thinking=True,
                supports_disable=False,
                supports_effort=False,
                supported_efforts=("default",),
                effort_wire_map={},
                min_enabled_effort="default",
            )
        # `kimi-k3*`, `kimi-k2*` coding endpoints, `kimi-thinking*`
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="openai",
            supports_thinking=True,
            supports_disable=False,
            supports_effort=True,
            supported_efforts=("default", "low", "high", "max"),
            effort_wire_map=ds_map,
            min_enabled_effort="low",
            requires_reasoning_content=("kimi-k3" in m),
        )

    # 5. Volcengine Ark / Doubao family
    if "doubao" in m or "volces.com" in u_low:
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="volcengine",
            supports_thinking=True,
            supports_disable=True,
            supports_effort=True,
            supported_efforts=("disabled", "default", "low", "medium", "high"),
            effort_wire_map={"minimal": "low", "low": "low", "medium": "medium", "high": "high", "max": "high"},
            disable_wire_effort="minimal",
        )

    # 6. MiniMax family (`MiniMax-M3.1*` / `M4` / `M2.7` forced thinking vs `MiniMax-M3` disable-capable)
    if "minimax" in m or "minimax.io" in u_low or "minimaxi.com" in u_low:
        is_m3_exact = bool(re.search(r"minimax-m3(?:$|[-_](?!1))", m)) and "m3.1" not in m
        if is_m3_exact:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="deepseek",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=True,
                supported_efforts=("disabled", "default", "low", "medium", "high"),
                effort_wire_map=qwen_map,
            )
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="openai",
            supports_thinking=True,
            supports_disable=False,
            supports_effort=True,
            supported_efforts=("default", "low", "medium", "high", "max"),
            effort_wire_map=qwen_map,
            min_enabled_effort="low",
        )

    # 7. OpenAI family on Chat Completions
    if any(m.startswith(p) for p in ("gpt-", "o1", "o3", "o4", "chatgpt-")):
        if any(m.startswith(p) for p in ("gpt-4o", "gpt-4.1", "gpt-4-turbo", "gpt-4-", "gpt-3.5", "chatgpt-4o")):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        is_forced_oa = any(m.startswith(p) for p in ("o1", "o3", "o4", "gpt-6"))
        is_orig_gpt5 = m in ("gpt-5", "gpt-5-mini", "gpt-5-nano") or m.startswith(("gpt-5-2025", "gpt-5-mini-2025"))
        is_gpt54 = m.startswith("gpt-5.4")
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="openai",
            supports_thinking=True,
            supports_disable=not is_forced_oa,
            supports_effort=True,
            supported_efforts=("default", "low", "medium", "high", "max")
            if is_forced_oa
            else ("disabled", "default", "minimal", "low", "medium", "high", "max"),
            effort_wire_map=oa_xhigh_map if m.startswith(("gpt-5.", "gpt-6")) else qwen_map,
            disable_wire_effort=None if is_forced_oa else ("minimal" if is_orig_gpt5 else "none"),
            min_enabled_effort="low",
            use_max_completion_tokens=is_openai_official,
            omit_max_tokens_when_none=(is_openai_official and is_gpt54),
        )

    # 8. Anthropic Claude via OpenAI-compatible relay (OpenRouter / OneAPI / NewAPI / LiteLLM)
    if "claude" in m:
        if any(k in m for k in ("claude-3-5", "claude-3-haiku", "claude-3-opus", "claude-3-sonnet", "claude-2")):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        is_claude5 = any(k in m for k in ("claude-5", "claude-opus-5", "claude-sonnet-5", "claude-fable", "opus-5", "sonnet-5"))
        if is_claude5:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="openai",
                supports_thinking=True,
                supports_disable=False,
                supports_effort=True,
                supported_efforts=("default", "low", "medium", "high", "max"),
                effort_wire_map=qwen_map,
                min_enabled_effort="low",
            )
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="openai",
            supports_thinking=True,
            supports_disable=True,
            supports_effort=True,
            supported_efforts=("disabled", "default", "low", "medium", "high"),
            effort_wire_map=qwen_map,
            disable_wire_effort="none" if "openrouter.ai" in u_low else None,
        )

    # 9. Google Gemini via OpenAI-compatible endpoint
    if "gemini" in m or "generativelanguage.googleapis.com" in u_low:
        if any(k in m for k in ("gemini-1.5", "gemini-2.0")):
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="none",
                supports_thinking=False,
                supports_disable=True,
                supports_effort=False,
                supported_efforts=(),
                effort_wire_map={},
            )
        if "gemini-2.5-flash" in m:
            return ModelThinkingSpec(
                protocol=wire_proto,
                thinking_format="openai",
                supports_thinking=True,
                supports_disable=True,
                supports_effort=True,
                supported_efforts=("disabled", "default", "low", "medium", "high"),
                effort_wire_map=qwen_map,
                disable_wire_effort="none",
            )
        is_flash_3plus = "flash" in m and any(k in m for k in ("gemini-3", "gemini-4"))
        min_eff = "minimal" if is_flash_3plus else "low"
        return ModelThinkingSpec(
            protocol=wire_proto,
            thinking_format="openai",
            supports_thinking=True,
            supports_disable=False,
            supports_effort=True,
            supported_efforts=("default", "minimal", "low", "medium", "high")
            if is_flash_3plus
            else ("default", "low", "medium", "high"),
            effort_wire_map=std_map if is_flash_3plus else qwen_map,
            min_enabled_effort=min_eff,
        )

    # 10. Unknown / custom-named gateway model in `auto` mode:
    # Expose full effort controls (`openai` standard `reasoning_effort`) and rely on runtime 400 fallback
    # if the upstream turns out to be a non-thinking or forced-thinking model.
    return ModelThinkingSpec(
        protocol=wire_proto,
        thinking_format="openai",
        supports_thinking=True,
        supports_disable=True,
        supports_effort=True,
        supported_efforts=("disabled", "default", "minimal", "low", "medium", "high", "max"),
        effort_wire_map=std_map,
        disable_wire_effort="none",
    )


def resolve_effective_effort(requested_effort: str, spec: ModelThinkingSpec, *, forced_min_effort: str = "") -> str:
    """Resolve the safe effective effort for `spec`, clamping `disabled` when the model forces thinking."""
    if not spec.supports_thinking or spec.thinking_format == "none":
        return "disabled"
    eff = normalize_reasoning_effort(requested_effort, fallback="low")
    if eff == "disabled":
        if forced_min_effort:
            return forced_min_effort
        if not spec.supports_disable:
            return spec.min_enabled_effort
    return eff


def compute_safe_max_tokens(
    base_max_tokens: int,
    effective_effort: str,
    spec: ModelThinkingSpec,
    *,
    is_reflection: bool = False,
) -> int:
    base = max(16, int(base_max_tokens or (1024 if is_reflection else 256)))
    if not spec.supports_thinking or spec.thinking_format == "none" or effective_effort == "disabled":
        return base
    floors = _REFLECT_THINKING_TOKEN_FLOORS if is_reflection else _FAST_THINKING_TOKEN_FLOORS
    floor = floors.get(effective_effort, 2048)
    return max(base, floor)


def resolve_wire_endpoint(base_url: str, wire_protocol: str) -> str:
    base = (base_url or "").strip().rstrip("/")
    low = base.lower()
    had_explicit_endpoint_suffix = False
    for suffix in ("/chat/completions", "/responses", "/messages"):
        if low.endswith(suffix):
            base = base[: -len(suffix)].rstrip("/")
            low = base.lower()
            had_explicit_endpoint_suffix = True
            break
    has_url_path = False
    if "://" in base:
        try:
            has_url_path = bool((urlparse(base).path or "").strip("/"))
        except ValueError:
            has_url_path = True
    else:
        has_url_path = "/" in base

    if wire_protocol == "openai_responses":
        if not has_url_path and not had_explicit_endpoint_suffix:
            return f"{base}/v1/responses"
        return f"{base}/responses"
    if wire_protocol == "anthropic_messages":
        if not had_explicit_endpoint_suffix and not low.endswith("/v1") and (not has_url_path or "anthropic.com" in low):
            return f"{base}/v1/messages"
        return f"{base}/messages"
    if not has_url_path and not had_explicit_endpoint_suffix:
        return f"{base}/v1/chat/completions"
    return f"{base}/chat/completions"


def build_wire_headers(base_headers: dict[str, str], api_key: str, wire_protocol: str) -> dict[str, str]:
    headers = dict(base_headers)
    if wire_protocol == "anthropic_messages":
        if api_key:
            headers["x-api-key"] = api_key
            headers.setdefault("Authorization", f"Bearer {api_key}")
        headers.setdefault("anthropic-version", "2023-06-01")
    return headers


def _ensure_assistant_reasoning_content(messages: list[dict[str, Any]]) -> list[dict[str, Any]]:
    out: list[dict[str, Any]] = []
    for msg in messages:
        if msg.get("role") == "assistant" and "reasoning_content" not in msg:
            patched = dict(msg)
            patched["reasoning_content"] = ""
            out.append(patched)
        else:
            out.append(msg)
    return out


def apply_openai_completions_thinking(
    payload: dict[str, Any],
    *,
    spec: ModelThinkingSpec,
    effective_effort: str,
    raw_model: str,
    stripped_params: set[str] | None = None,
) -> None:
    """Mutate a `/v1/chat/completions` payload in-place with exact vendor thinking fields."""
    stripped = stripped_params or set()
    if not spec.supports_thinking or spec.thinking_format == "none" or effective_effort == "default":
        return

    tf = spec.thinking_format
    m_low = (raw_model or "").strip().lower()

    if tf == "vllm":
        if "chat_template_kwargs" in stripped:
            return
        if effective_effort == "disabled":
            tk: dict[str, Any] = {"enable_thinking": False}
            if "deepseek" in m_low:
                tk["thinking_mode"] = "chat"
            payload["chat_template_kwargs"] = tk
            payload.pop("reasoning_effort", None)
        else:
            wire_eff = spec.effort_wire_map.get(effective_effort, "low")
            tk = {"enable_thinking": True, "reasoning_effort": wire_eff}
            if "deepseek" in m_low:
                tk["thinking_mode"] = "thinking"
            elif "reasoning_effort" not in stripped:
                payload["reasoning_effort"] = wire_eff
            payload["chat_template_kwargs"] = tk
        return

    if tf == "deepseek":
        if effective_effort == "disabled":
            if "thinking" not in stripped:
                payload["thinking"] = {"type": "disabled"}
            elif "reasoning_effort" not in stripped:
                payload["reasoning_effort"] = "none"
        else:
            if "thinking" not in stripped:
                payload["thinking"] = {"type": "enabled"}
            if spec.supports_effort and "reasoning_effort" not in stripped:
                wire_eff = spec.effort_wire_map.get(effective_effort, "low")
                if wire_eff:
                    payload["reasoning_effort"] = wire_eff
        return

    if tf == "qwen":
        if effective_effort == "disabled":
            if "enable_thinking" not in stripped:
                payload["enable_thinking"] = False
        else:
            if "enable_thinking" not in stripped:
                payload["enable_thinking"] = True
            if spec.supports_effort and "reasoning_effort" not in stripped:
                wire_eff = spec.effort_wire_map.get(effective_effort, "low")
                if wire_eff:
                    payload["reasoning_effort"] = wire_eff
        return

    if tf == "zai":
        if effective_effort == "disabled":
            if "thinking" not in stripped:
                payload["thinking"] = {"type": "disabled"}
        else:
            if "thinking" not in stripped:
                payload["thinking"] = {"type": "enabled", "clear_thinking": False}
            if spec.supports_effort and "reasoning_effort" not in stripped:
                wire_eff = spec.effort_wire_map.get(effective_effort, "low")
                if wire_eff:
                    payload["reasoning_effort"] = wire_eff
        return

    if tf == "volcengine":
        if effective_effort == "disabled":
            if "thinking" not in stripped:
                payload["thinking"] = {"type": "disabled"}
            elif "reasoning_effort" not in stripped:
                payload["reasoning_effort"] = "minimal"
        else:
            if "thinking" not in stripped:
                payload["thinking"] = {"type": "enabled"}
            if spec.supports_effort and "reasoning_effort" not in stripped:
                wire_eff = spec.effort_wire_map.get(effective_effort, "low")
                if wire_eff:
                    payload["reasoning_effort"] = wire_eff
        return

    # Default `"openai"` thinking format (`reasoning_effort`)
    if "reasoning_effort" in stripped:
        return
    if effective_effort == "disabled":
        if spec.disable_wire_effort:
            payload["reasoning_effort"] = spec.disable_wire_effort
    else:
        wire_eff = spec.effort_wire_map.get(effective_effort, "low")
        if wire_eff:
            payload["reasoning_effort"] = wire_eff


def convert_messages_to_openai_responses_input(messages: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Convert OpenAI Chat Completions `messages` (including base64 / cache:// images) into `/v1/responses` `input`."""
    items: list[dict[str, Any]] = []
    for msg in messages:
        role = str(msg.get("role") or "user").strip().lower()
        out_role = "developer" if role == "system" else ("assistant" if role == "assistant" else "user")
        text_type = "output_text" if out_role == "assistant" else "input_text"
        content = msg.get("content")
        parts_out: list[dict[str, Any]] = []
        if isinstance(content, str):
            if content:
                parts_out.append({"type": text_type, "text": content})
        elif isinstance(content, list):
            for part in content:
                if not isinstance(part, dict):
                    continue
                ptype = part.get("type")
                if ptype == "text":
                    txt = str(part.get("text") or "")
                    if txt:
                        parts_out.append({"type": text_type, "text": txt})
                elif ptype == "image_url" and out_role != "assistant":
                    iu = part.get("image_url")
                    url = iu.get("url") if isinstance(iu, dict) else (iu if isinstance(iu, str) else "")
                    if isinstance(url, str) and url and not url.startswith("cache://"):
                        parts_out.append({"type": "input_image", "image_url": url})
        if parts_out:
            items.append({"role": out_role, "content": parts_out})
    return items


def build_openai_responses_payload(
    *,
    model: str,
    messages: list[dict[str, Any]],
    stream: bool,
    max_tokens: int,
    temperature: float | None,
    omit_temperature: bool,
    json_mode: bool,
    spec: ModelThinkingSpec,
    effective_effort: str,
    stripped_params: set[str] | None = None,
) -> dict[str, Any]:
    stripped = stripped_params or set()
    payload: dict[str, Any] = {
        "model": model,
        "input": convert_messages_to_openai_responses_input(messages),
        "stream": bool(stream),
        "store": False,
        "max_output_tokens": max(16, int(max_tokens)),
    }
    if json_mode:
        payload["text"] = {"format": {"type": "json_object"}}
    if (
        temperature is not None
        and temperature >= 0
        and not omit_temperature
        and (not spec.supports_thinking or effective_effort == "disabled")
    ):
        payload["temperature"] = temperature

    if spec.supports_thinking and spec.thinking_format != "none" and "reasoning" not in stripped:
        if effective_effort == "disabled":
            dis_val = spec.disable_wire_effort or "none"
            payload["reasoning"] = {"effort": dis_val}
        elif effective_effort != "default":
            wire_eff = spec.effort_wire_map.get(effective_effort, "low")
            payload["reasoning"] = {"effort": wire_eff, "summary": "auto"}
    return payload


def _parse_data_image_uri(uri: str) -> tuple[str, str] | None:
    if not uri.startswith("data:image/"):
        return None
    semi = uri.find(";base64,")
    if semi < 0:
        return None
    mime = uri[5:semi]
    b64 = uri[semi + 8 :]
    if not mime or not b64:
        return None
    return mime, b64


def build_anthropic_messages_payload(
    *,
    model: str,
    messages: list[dict[str, Any]],
    stream: bool,
    max_tokens: int,
    temperature: float | None,
    omit_temperature: bool,
    json_mode: bool = False,
    spec: ModelThinkingSpec,
    effective_effort: str,
    stripped_params: set[str] | None = None,
) -> dict[str, Any]:
    stripped = stripped_params or set()
    system_chunks: list[str] = []
    anth_msgs: list[dict[str, Any]] = []

    for msg in messages:
        role = str(msg.get("role") or "user").strip().lower()
        content = msg.get("content")
        if role == "system":
            if isinstance(content, str) and content.strip():
                system_chunks.append(content.strip())
            elif isinstance(content, list):
                for p in content:
                    if isinstance(p, dict) and p.get("type") == "text" and p.get("text"):
                        system_chunks.append(str(p["text"]).strip())
            continue

        out_role = "assistant" if role == "assistant" else "user"
        blocks: list[dict[str, Any]] = []
        if isinstance(content, str):
            if content:
                blocks.append({"type": "text", "text": content})
        elif isinstance(content, list):
            for p in content:
                if not isinstance(p, dict):
                    continue
                ptype = p.get("type")
                if ptype == "text" and p.get("text"):
                    blocks.append({"type": "text", "text": str(p["text"])})
                elif ptype == "image_url" and out_role == "user":
                    iu = p.get("image_url")
                    url = iu.get("url") if isinstance(iu, dict) else ""
                    if isinstance(url, str):
                        parsed_img = _parse_data_image_uri(url)
                        if parsed_img is not None:
                            mime, b64 = parsed_img
                            blocks.append(
                                {
                                    "type": "image",
                                    "source": {"type": "base64", "media_type": mime, "data": b64},
                                }
                            )
                        elif url.startswith(("http://", "https://")):
                            blocks.append({"type": "image", "source": {"type": "url", "url": url}})
        if not blocks:
            continue
        if anth_msgs and anth_msgs[-1]["role"] == out_role:
            anth_msgs[-1]["content"].extend(blocks)
        else:
            anth_msgs.append({"role": out_role, "content": blocks})

    eff_max = max(256, int(max_tokens))
    thinking_active = False

    payload: dict[str, Any] = {
        "model": model,
        "messages": anth_msgs,
        "stream": bool(stream),
    }
    if json_mode:
        json_rule = (
            "Respond with a single valid raw JSON object only. "
            "Do not wrap the JSON in markdown code fences or add any text outside the JSON object."
        )
        if not any(json_rule in s for s in system_chunks):
            system_chunks.append(json_rule)
    if system_chunks:
        payload["system"] = "\n\n".join(system_chunks)

    if spec.supports_thinking and spec.thinking_format != "none" and "thinking" not in stripped:
        if spec.thinking_format == "claude_adaptive":
            thinking_active = True
            payload["thinking"] = {"type": "adaptive"}
            if effective_effort not in ("default", "disabled") and "output_config" not in stripped:
                wire_eff = spec.effort_wire_map.get(effective_effort, "low")
                payload["output_config"] = {"effort": wire_eff}
            eff_max = max(eff_max, 4096)
        elif spec.thinking_format == "claude_budget":
            if effective_effort != "disabled" and effective_effort != "default":
                thinking_active = True
                budget = _ANTHROPIC_BUDGET_TOKENS.get(effective_effort, 2048)
                payload["thinking"] = {"type": "enabled", "budget_tokens": budget}
                eff_max = max(eff_max, budget + 1024)

    payload["max_tokens"] = eff_max
    if not thinking_active and temperature is not None and temperature >= 0 and not omit_temperature:
        payload["temperature"] = temperature
    return payload


def build_slot_payload(
    *,
    model: str,
    base_url: str,
    messages: list[dict[str, Any]],
    stream: bool,
    base_max_tokens: int,
    temperature: float | None,
    omit_temperature: bool,
    json_mode: bool,
    spec: ModelThinkingSpec,
    requested_effort: str,
    is_reflection: bool = False,
    forced_min_effort: str = "",
    stripped_params: set[str] | None = None,
    force_max_completion_tokens: bool = False,
) -> dict[str, Any]:
    """Unified payload builder for both Fast (Action) and Slow (Planning) slots across all 3 protocols."""
    effective_effort = resolve_effective_effort(
        requested_effort,
        spec,
        forced_min_effort=forced_min_effort,
    )
    safe_max_tokens = compute_safe_max_tokens(
        base_max_tokens,
        effective_effort,
        spec,
        is_reflection=is_reflection,
    )

    if spec.protocol == "openai_responses":
        return build_openai_responses_payload(
            model=model,
            messages=messages,
            stream=stream,
            max_tokens=safe_max_tokens,
            temperature=temperature,
            omit_temperature=omit_temperature,
            json_mode=json_mode,
            spec=spec,
            effective_effort=effective_effort,
            stripped_params=stripped_params,
        )

    if spec.protocol == "anthropic_messages":
        return build_anthropic_messages_payload(
            model=model,
            messages=messages,
            stream=stream,
            max_tokens=safe_max_tokens,
            temperature=temperature,
            omit_temperature=omit_temperature,
            json_mode=json_mode,
            spec=spec,
            effective_effort=effective_effort,
            stripped_params=stripped_params,
        )

    # `openai_completions` (`/v1/chat/completions`)
    wire_msgs = _ensure_assistant_reasoning_content(messages) if spec.requires_reasoning_content else messages
    payload: dict[str, Any] = {
        "model": model,
        "messages": wire_msgs,
        "stream": bool(stream),
    }
    if stream:
        payload["stream_options"] = {"include_usage": True}
    if json_mode and "response_format" not in (stripped_params or set()):
        payload["response_format"] = {"type": "json_object"}

    if not (spec.omit_max_tokens_when_none and effective_effort == "disabled"):
        tok_field = (
            "max_completion_tokens"
            if (spec.use_max_completion_tokens or force_max_completion_tokens)
            else "max_tokens"
        )
        payload[tok_field] = safe_max_tokens

    if temperature is not None and temperature >= 0 and not omit_temperature:
        payload["temperature"] = temperature

    apply_openai_completions_thinking(
        payload,
        spec=spec,
        effective_effort=effective_effort,
        raw_model=model,
        stripped_params=stripped_params,
    )
    return payload


def normalize_usage_dict(
    raw_usage: dict[str, Any] | None,
    wire_protocol: str,
    prev_usage: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Merge and normalize protocol-specific usage fields into OpenAI `prompt_tokens` / `cached_tokens`.

    Ensures upstream `SharedKVCacheMemory32K.record_usage()` accurately tracks prompt budget and cache hits
    across `/v1/responses` (`input_tokens`) and `/v1/messages` (`input_tokens` + `cache_*_input_tokens`).
    """
    merged: dict[str, Any] = {}
    if isinstance(prev_usage, dict):
        merged.update(prev_usage)
    if isinstance(raw_usage, dict):
        merged.update(raw_usage)
    if not merged:
        return {}

    if wire_protocol == "openai_responses":
        in_tok = merged.get("input_tokens")
        out_tok = merged.get("output_tokens")
        if isinstance(in_tok, int) and not isinstance(in_tok, bool):
            merged["prompt_tokens"] = in_tok
        if isinstance(out_tok, int) and not isinstance(out_tok, bool):
            merged["completion_tokens"] = out_tok
        pt = merged.get("prompt_tokens")
        ct = merged.get("completion_tokens")
        if isinstance(pt, int) and isinstance(ct, int) and "total_tokens" not in merged:
            merged["total_tokens"] = pt + ct
        in_details = merged.get("input_tokens_details")
        if isinstance(in_details, dict) and isinstance(in_details.get("cached_tokens"), int):
            pt_details = dict(merged.get("prompt_tokens_details") or {})
            pt_details["cached_tokens"] = int(in_details["cached_tokens"])
            merged["prompt_tokens_details"] = pt_details
        return merged

    if wire_protocol == "anthropic_messages":
        in_tok = merged.get("input_tokens")
        cache_create = merged.get("cache_creation_input_tokens", 0)
        cache_read = merged.get("cache_read_input_tokens", 0)
        out_tok = merged.get("output_tokens")
        has_in = any(
            isinstance(v, int) and not isinstance(v, bool)
            for v in (in_tok, merged.get("cache_creation_input_tokens"), merged.get("cache_read_input_tokens"))
        )
        if has_in:
            base_in = int(in_tok) if (isinstance(in_tok, int) and not isinstance(in_tok, bool)) else 0
            cc_in = int(cache_create) if (isinstance(cache_create, int) and not isinstance(cache_create, bool)) else 0
            cr_in = int(cache_read) if (isinstance(cache_read, int) and not isinstance(cache_read, bool)) else 0
            merged["prompt_tokens"] = base_in + cc_in + cr_in
            if isinstance(merged.get("cache_read_input_tokens"), int) and not isinstance(
                merged.get("cache_read_input_tokens"), bool
            ):
                pt_details = dict(merged.get("prompt_tokens_details") or {})
                pt_details["cached_tokens"] = cr_in
                merged["prompt_tokens_details"] = pt_details
        if isinstance(out_tok, int) and not isinstance(out_tok, bool):
            merged["completion_tokens"] = out_tok
        pt = merged.get("prompt_tokens")
        ct = merged.get("completion_tokens")
        if isinstance(pt, int) and isinstance(ct, int):
            merged["total_tokens"] = pt + ct
        return merged

    return merged


def parse_non_stream_response(data: dict[str, Any], wire_protocol: str) -> tuple[str, str, dict[str, Any]]:
    """Extract `(content, reasoning_content, usage)` uniformly from any of the 3 protocols."""
    raw_usage = data.get("usage") if isinstance(data.get("usage"), dict) else {}
    usage = normalize_usage_dict(raw_usage, wire_protocol)

    if wire_protocol == "openai_responses":
        text_chunks: list[str] = []
        reasoning_chunks: list[str] = []
        used_top_output_text = False
        if isinstance(data.get("output_text"), str) and data["output_text"].strip():
            text_chunks.append(data["output_text"].strip())
            used_top_output_text = True
        for item in data.get("output") or []:
            if not isinstance(item, dict):
                continue
            itype = item.get("type")
            if itype == "message" and not used_top_output_text:
                for c in item.get("content") or []:
                    if isinstance(c, dict) and c.get("type") in ("output_text", "text") and c.get("text"):
                        text_chunks.append(str(c["text"]))
            elif itype == "reasoning":
                for s in item.get("summary") or []:
                    if isinstance(s, dict) and s.get("text"):
                        reasoning_chunks.append(str(s["text"]))
        return "".join(text_chunks).strip(), "\n".join(reasoning_chunks).strip(), usage

    if wire_protocol == "anthropic_messages":
        text_chunks = []
        reasoning_chunks = []
        for blk in data.get("content") or []:
            if not isinstance(blk, dict):
                continue
            btype = blk.get("type")
            if btype == "text" and blk.get("text"):
                text_chunks.append(str(blk["text"]))
            elif btype == "thinking" and blk.get("thinking"):
                reasoning_chunks.append(str(blk["thinking"]))
        return "".join(text_chunks).strip(), "\n".join(reasoning_chunks).strip(), usage

    choices = data.get("choices") or []
    msg = choices[0].get("message") if choices and isinstance(choices[0], dict) else {}
    if not isinstance(msg, dict):
        msg = {}
    content = str(msg.get("content") or "").strip()
    reasoning = str(msg.get("reasoning_content") or msg.get("reasoning") or "").strip()
    return content, reasoning, usage


def extract_stream_sse_delta(
    ev: dict[str, Any],
    wire_protocol: str,
) -> tuple[str | None, dict[str, Any] | None, str | None]:
    """Parse one `data: {...}` JSON object into `(text_delta, usage_dict, error_message)`."""
    if wire_protocol == "openai_responses":
        etype = str(ev.get("type") or "")
        if etype in ("error", "response.failed"):
            err_obj = ev.get("error") or (ev.get("response") or {}).get("error") or ev
            return None, None, f"Responses API stream error: {str(err_obj)[:240]}"
        if etype == "response.output_text.delta":
            delta_txt = ev.get("delta")
            return (str(delta_txt) if delta_txt else None), None, None
        if etype == "response.completed":
            resp_obj = ev.get("response") if isinstance(ev.get("response"), dict) else {}
            u = resp_obj.get("usage") if isinstance(resp_obj.get("usage"), dict) else None
            return None, u, None
        return None, None, None

    if wire_protocol == "anthropic_messages":
        etype = str(ev.get("type") or "")
        if etype == "error":
            return None, None, f"Anthropic stream error: {str(ev.get('error'))[:240]}"
        if etype == "message_start":
            msg = ev.get("message") if isinstance(ev.get("message"), dict) else {}
            u = msg.get("usage") if isinstance(msg.get("usage"), dict) else None
            return None, u, None
        if etype == "message_delta":
            u = ev.get("usage") if isinstance(ev.get("usage"), dict) else None
            return None, u, None
        if etype == "content_block_delta":
            delta = ev.get("delta") if isinstance(ev.get("delta"), dict) else {}
            if delta.get("type") == "text_delta" and delta.get("text"):
                return str(delta["text"]), None, None
        return None, None, None

    # `openai_completions`
    if ev.get("error") is not None:
        return None, None, f"Chat Completions stream error: {str(ev.get('error'))[:240]}"
    usage = ev.get("usage") if isinstance(ev.get("usage"), dict) else None
    choices = ev.get("choices") or []
    if not choices or not isinstance(choices[0], dict):
        return None, usage, None
    delta = choices[0].get("delta")
    if not isinstance(delta, dict):
        return None, usage, None
    content = delta.get("content")
    return (str(content) if content else None), usage, None


def classify_recoverable_400(
    status_code: int,
    body: str,
    payload: dict[str, Any],
) -> tuple[str, str] | None:
    """Inspect an HTTP 400/422 error body to trigger automatic 1-shot session-cached recovery.

    Returns `(action, detail)` where `action` is one of:
      - `"force_min_thinking"`: model forbids disabling thinking -> retry clamped to `"low"`.
      - `"strip_param"`: strict endpoint rejected `detail` field (`thinking`, `enable_thinking`,
        `reasoning_effort`, `chat_template_kwargs`, `reasoning`, `output_config`, `response_format`).
      - `"use_max_completion_tokens"`: endpoint requires `max_completion_tokens` instead of `max_tokens`.
    """
    if status_code not in (400, 422):
        return None
    try:
        from .runtime_guards import _is_context_overflow_error

        if _is_context_overflow_error(body or "")[0]:
            return None
    except Exception:
        pass
    low = (body or "").lower()

    if "max_completion_tokens" in low and "max_tokens" in payload:
        return ("use_max_completion_tokens", "max_completion_tokens")

    # 1. Forced-thinking model rejecting disabled / none / enable_thinking=false
    trying_to_disable = (
        (isinstance(payload.get("thinking"), dict) and payload["thinking"].get("type") == "disabled")
        or payload.get("enable_thinking") is False
        or payload.get("reasoning_effort") in ("none", "minimal")
        or (isinstance(payload.get("reasoning"), dict) and payload["reasoning"].get("effort") in ("none", "minimal"))
    )
    is_unsupported_param = any(
        k in low
        for k in (
            "extra inputs are not permitted",
            "extra_forbidden",
            "unrecognized request argument",
            "unrecognized parameter",
            "unknown field",
            "unexpected keyword",
            "unknown parameter",
            "unsupported parameter",
            "does not support parameter",
            "not support parameter",
            "parameter is not supported",
            "is not supported for this model",
            "not supported with this model",
        )
    )
    if trying_to_disable and any(
        phrase in low
        for phrase in (
            "requires adaptive thinking",
            "cannot be disabled",
            "can not be disabled",
            "'disabled' is not supported",
            "\"disabled\" is not supported",
            "disabled is not supported",
            "thinking mode cannot",
            "thinking cannot be disabled",
            "not support disabled",
            "does not support 'none'",
            "does not support \"none\"",
            "cannot be 'none'",
            "cannot be \"none\"",
            "invalid value: 'none'",
            "invalid value 'none'",
            "enable_thinking must be true",
            "enable_thinking cannot be false",
            "only thinking mode",
            "reasoning is mandatory",
            "2013",
        )
    ):
        if not is_unsupported_param:
            return ("force_min_thinking", "low")

    # 2. Unknown / unsupported thinking or format parameter on a strict endpoint
    for candidate in (
        "chat_template_kwargs",
        "enable_thinking",
        "output_config",
        "thinking",
        "reasoning_effort",
        "reasoning",
        "response_format",
    ):
        if candidate in payload and candidate in low:
            if any(
                k in low
                for k in (
                    "extra inputs",
                    "unrecognized",
                    "unknown",
                    "unsupported",
                    "not permitted",
                    "unexpected",
                    "invalid",
                    "not allowed",
                )
            ):
                return ("strip_param", candidate)

    return None
