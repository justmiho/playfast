"""Plugin: Two-Stage KV-Cache-Friendly Sliding Memory Compaction (`MemoryCompactionPlugin`).

Wraps unmodified upstream `skydive_agent.context.memory.SharedKVCacheMemory32K` and
`skydive_agent.agent.reflector.PostActionReflector` with non-intrusive pagoda compaction:
  1. **Strict Append-Only Below Watermark**:
     Zero mutations to historical turns while below `evict_high_ratio` / `rollover_idle_ratio`,
     preserving 100% Prefix KV-Cache hits on both Fast and Slow slots. `Message 0`
     (System Prompt) is never mutated.
  2. **Stage 1 — Batch Old-Image Pruning + Fixed Boilerplate Stripping + Direct Recall Pointers**:
     Upon hitting a sliding-window watermark, keeps the most recent `12~15` (`14`) steps'
     real-time screenshots untouched, strips `frame` / `extra_frames` from older unpinned
     turns after `pin_end` (preserving `[archived img seq=... in history.txt] (recall_history seq A-B)`),
     and removes repeated fixed template headers/footers while retaining 100% of user
     instructions, action commands, execution results/feedback, OS deltas, tool outputs,
     and slow-brain JSON plans.
  3. **Stage 2 — Immutable `FoldBlock` Pagoda (`Tier-1` -> `Tier-2`, `max_summary_chars = 4800`)**:
     Each eviction batch is folded once ("Fold Once") into immutable `Tier-1 FoldBlock`(s)
     never re-mixed into new turns. When `Tier-1` count or total length exceeds budget,
     earliest blocks promote into compact `Tier-2 FoldBlock` milestones via deterministic
     `KEEP / DROP` priority aggregation (preserving user instructions/constraints,
     deduplicated dead-ends/errors, and slow-brain conclusions — never FIFO head-dropping).
  4. **Async Slow-Brain Bypass `KEEP / DROP` Distillation & Lossless Local Fallback**:
     After `PostActionReflector.evaluate` finishes (never blocking the fast action loop),
     only the Slow Brain client executes an isolated, image-free JSON distillation call
     (with optional incremental gated pre-folding at >= 80% budget). Any failure, timeout,
     missing key, or Realtime mode silently falls back to the deterministic `FoldBlock`.
"""
from __future__ import annotations

import asyncio
from dataclasses import dataclass, field
import inspect
import json
import re
import sys
import time
from typing import Any

try:
    import httpx
except Exception:  # pragma: no cover - optional degraded guard
    httpx = None  # type: ignore[assignment]

from . import BridgePlugin, PluginManager
from .llm_dialect import (
    build_slot_payload,
    build_wire_headers,
    classify_recoverable_400,
    infer_model_thinking_spec,
    is_local_or_lan_url,
    parse_non_stream_response,
    resolve_wire_endpoint,
)

DEFAULT_MAX_SUMMARY_CHARS = 4800
LEGACY_UPSTREAM_MAX_SUMMARY_CHARS = 3200
DEFAULT_KEEP_RECENT_IMAGE_STEPS = 14
DEFAULT_SAFE_RATIO_AFTER_PRUNE = 0.65
MAX_ARCHIVED_LINES = 240
MAX_SNIPPET_BODY_CHARS = 220
MAX_USER_REQ_SNIPPET_BODY_CHARS = 600

SUMMARY_HEADER = (
    "[ARCHIVED MEMORY SUMMARY — older middle turns compacted to preserve KV-cache window budget; "
    "full verbatim log & screenshot paths are persisted in history.txt]"
)
MAX_TURNS_PER_TIER1_BLOCK = 32
SINGLE_TIER1_BATCH_THRESHOLD = 40
MIN_TAIL_CHUNK_TURNS = 8
TIER1_PROMOTION_THRESHOLD = 7
TIER1_ASYNC_PROMOTION_THRESHOLD = 6
DEFAULT_TIER2_TARGET_CHARS = 720
MAX_DISTILLED_SUMMARY_CHARS = 850
MAX_TIER2_SOURCE_SNIPPETS = 80
MAX_DISTILL_BLOCKS_PER_REFLECT = 1
PREFOLD_HIGH_RATIO = 0.80
PREFOLD_MIN_TEXT_PAIRS = 12
FOLD_DISTILL_MAX_TOKENS = 420
FOLD_DISTILL_TIMEOUT_CAP_S = 3.5
FOLD_DISTILL_GRACE_WAIT_S = 0.25
MAX_BLOCK_DISTILL_ATTEMPTS = 2

_FOLD_DISTILL_SYSTEM_PROMPT = (
    "You are an isolated background memory compactor for a GUI agent. "
    "Distill the provided historical action timeline (or earlier summary blocks) into a dense, factual summary.\n"
    "KEEP (highest priority):\n"
    "1) User's original goal and ANY mid-task instructions, preferences, rules, or prohibitions (verbatim intent).\n"
    "2) Proven failed dead-ends, error codes (e.g. ERR(...), UIPI/permission denial, no-effect/3-strike warnings) and why.\n"
    "3) Confirmed milestones, key UI/state conclusions, and core `[Slow Reflect: ...]` conclusions.\n"
    "DROP (remove completely):\n"
    "1) Superseded intermediate click/drag/scroll pixel coordinates.\n"
    "2) Repetitive waits and outdated transient screen descriptions.\n"
    "3) Fixed system template boilerplate.\n"
    "Output strict JSON ONLY: {\"summary\": \"...\"} (concise semicolon-separated or short clauses, ~120-220 tokens, no markdown)."
)

_LEADING_TS_MODE_RE = re.compile(
    r"^(\[(?:\d{4}-\d{2}-\d{2}\s+)?\d{2}:\d{2}:\d{2}(?:\.\d+)?\])\s*\[MODE:\s*[A-Z0-9_]+\]\s*$"
)
_PURE_MODE_RE = re.compile(r"^\[MODE:\s*[A-Z0-9_]+\]\s*$")
_ARCHIVED_IMG_SEQ_RE = re.compile(
    r"\[archived img seq=([0-9,.\s?]+)(?:\s+in\s+history\.txt)?\]",
    re.IGNORECASE,
)
_THINK_BLOCK_RE = re.compile(r"<think>.*?</think>", re.IGNORECASE | re.DOTALL)
_ARCHIVED_IMG_SEQ_LINE_RE = re.compile(
    r"^\[archived img seq=([0-9,.\s?]+)(?:\s+in\s+history\.txt)?\](?:\s*\(recall_history\s+seq\s+\d+-\d+\))?\s*$",
    re.IGNORECASE,
)
_INLINE_SCREENSHOT_SEQ_RE = re.compile(
    r"^(?:Initial|Post-action)\s+screenshot\s+seq=(\d+)\b",
    re.IGNORECASE,
)
_SNIPPET_PREFIX_RE = re.compile(
    r"^-\s*\[[^\]]+\]\s*\([^)]+\)(?:\s*\[img seq=[^\]]+\])?:\s*"
)
_BLOCK_TAG_PREFIX_RE = re.compile(r"^-\s*\[(?:User|DeadEnd/Err|Milestone|Detail)\]\s*", re.IGNORECASE)
_ACTION_EXEC_ITEM_RE = re.compile(
    r"^-\s*(?:\[(?:\d{4}-\d{2}-\d{2}\s+)?\d{2}:\d{2}:\d{2}(?:\.\d+)?\]\s*)?(.+)$"
)
_CROSSHAIR_TAIL_RE = re.compile(
    r"\s*\(red crosshair marks exact landing point\s*(\d+\s*,\s*\d+)\)",
    re.IGNORECASE,
)
_STEP_LINE_RE = re.compile(r"^(?:Step:\s*\d+/\d+(?:\s*\(fast\s+\d+/\d+\))?|Completed step:\s*\d+)\s*$", re.IGNORECASE)
_GOAL_RULE_ITEM_RE = re.compile(
    r"^(?:Execution Rules:|1\.\s*Keep advancing step by step|2\.\s*Do NOT finish after a mere intermediate step|3\.\s*If an unrecoverable blocker requires human action)",
    re.IGNORECASE,
)
_ERR_COUNT_TAIL_RE = re.compile(r"\s*\(x(\d+)\)\s*$")
_DIGITS_RE = re.compile(r"\d+")

_STAGE1_BOILERPLATE_PREFIXES = (
    "Screenshot resolution:",
    "Coordinates: normalized",
    "Zoomed 1:1 ROI active (",
    "Initial screenshot seq=",
    "Post-action screenshot seq=",
    "No new screenshot attached (full history archived in",
    "History archived in ",
    "Motion sequence attached (",
    "Live screen updated while planning (",
    "Archived history time range:",
    "(Tools available via next_action_plan:",
    "Inspect the latest screenshot and stream updates.",
    "Emit exactly one GUI command,",
    "Emit the next ",
    "Output ONLY executable action lines",
    "Evaluate the live partial speech together with the current screen",
    "The screen visually changed while you are observing live.",
    "If the user asked you to monitor, watch, or report/narrate screen changes",
    "Critically verify from the screenshot whether the ENTIRE goal",
    "Return strict JSON with exact keys:",
    "Return strict JSON ONLY with keys:",
)

_TOOL_TRAILING_INSTRUCTION_PREFIXES = (
    "Use the recalled operations and attached historical screenshots above",
    "Use the command result above to decide whether the goal is now complete",
    "Return strict JSON",
    "Emit exactly one GUI command,",
    "Emit the next ",
    "Inspect the latest screenshot and stream updates.",
)

_P0_USER_PREFIXES = (
    "user request",
    "new user request",
    "immediate user instruction",
    "overall goal:",
    "overall goal",
    "user goal",
    "original goal",
    "partial utterance so far:",
    "partial user speech:",
    "user guidance:",
    "user guidance / preferences:",
    "user preference:",
    "- [user]",
    "[user]",
    "保留口令",
    "用户要求",
    "用户指令",
    "用户偏好",
    "用户口令",
    "禁忌：",
    "禁忌:",
    "约束：",
    "约束:",
    "never ",
    "do not ",
    "must not ",
)

_P0_DISTILLED_PROHIBITION_KEYWORDS = (
    "严禁",
    "切勿",
    "禁止",
    "不得",
    "不要",
    "must not",
    "never ",
    "do not ",
)

_NON_USER_SYSTEM_OR_ACTION_PREFIXES = (
    "[slow reflect:",
    "[watch cleanup:",
    "plan:",
    "previous action:",
    "actions:",
    "warning:",
    "important:",
    "[3-strike no-effect guard]",
    "[action feedback]",
    "[screen diff]",
    "recalled:",
    "bash:",
    "[user stopped task",
    "[system notice]",
    "[system continuation]",
    "trigger:",
    "goal:",
    "- [deadend/err]",
    "[deadend/err]",
    "- [milestone]",
    "[milestone]",
)

_P1_ERROR_MARKERS = (
    "ERR(",
    "-> error:",
    "WARNING:",
    "[3-Strike No-Effect Guard]",
    "uipi_blocked",
    "denied",
    "blocked",
    "[Action Feedback]",
    "- [DeadEnd/Err] ",
)

_P2_MILESTONE_MARKERS = (
    "[Slow Reflect:",
    "[Watch Cleanup:",
    'done "',
    'say "',
    "escalate",
    "Recalled:",
    "Bash:",
    "- [Milestone] ",
)


@dataclass
class FoldBlock:
    block_id: int
    tier: int  # 1 = single-eviction fold block, 2 = multi-block merged milestone block
    ts_start: str
    ts_end: str
    seq_start: int | None
    seq_end: int | None
    turn_count: int
    summary: str
    raw_snippets: list[str] = field(default_factory=list)
    distilled: bool = False
    distill_attempts: int = 0

    def header(self) -> str:
        if self.seq_start is not None and self.seq_end is not None:
            return (
                f"[Block #{self.block_id} | Tier-{self.tier} | "
                f"{self.ts_start}..{self.ts_end} | recall_history seq {self.seq_start}-{self.seq_end}]"
            )
        return f"[Block #{self.block_id} | Tier-{self.tier} | {self.ts_start}..{self.ts_end}]"

    def render(self) -> str:
        hdr = self.header()
        body = (self.summary or "").strip()
        return f"{hdr}\n{body}" if body else hdr


def _parse_seq_ints(raw_seqs: str) -> list[int]:
    return [int(tok) for tok in _DIGITS_RE.findall(raw_seqs or "")]


def _format_archived_img_marker(raw_seqs: str) -> str:
    eff = (raw_seqs or "").strip()
    ints = _parse_seq_ints(eff)
    if ints:
        return f"[archived img seq={eff} in history.txt] (recall_history seq {min(ints)}-{max(ints)})"
    return f"[archived img seq={eff} in history.txt]"


def _fallback_format_ts(ts: float | None = None) -> str:
    val = time.time() if ts is None else float(ts)
    lt = time.localtime(val)
    ms = int(round((val - int(val)) * 1000.0)) % 1000
    return time.strftime("%H:%M:%S", lt) + f".{ms:03d}"


def _format_turn_ts(ts: float | None) -> str:
    try:
        from skydive_agent.types import format_ts

        return format_ts(ts)
    except Exception:
        return _fallback_format_ts(ts)


def _normalize_seq_span(raw_seqs: str) -> str:
    raw_tokens = [tok.strip() for tok in re.split(r"[,\s]+", raw_seqs.strip()) if tok.strip()]
    nums = [tok for tok in raw_tokens if tok != "?"]
    if not nums:
        return "?" if raw_tokens else ""
    if len(nums) == 1:
        return nums[0]
    if ".." in nums[0]:
        return nums[0]
    if len(nums) == 2:
        return f"{nums[0]},{nums[1]}"
    return f"{nums[0]}..{nums[-1]}"


def _strip_tool_output_sections(text: str) -> str:
    if not text:
        return ""
    out_lines: list[str] = []
    in_tool = False
    raw_lines = text.splitlines()
    tail_start = max(0, len(raw_lines) - 6)
    for idx, raw_line in enumerate(raw_lines):
        stripped = raw_line.strip()
        if stripped.startswith(("[BASH TOOL RESULT]", "[RECALLED HISTORY FROM", "Recalled excerpts from ")):
            in_tool = True
            continue
        if in_tool:
            unindented = bool(raw_line) and not raw_line[0].isspace()
            near_tail = idx >= tail_start
            is_tail_marker = (
                bool(_ARCHIVED_IMG_SEQ_LINE_RE.match(stripped))
                and "(recall_history seq " in stripped.lower()
            )
            if is_tail_marker or (
                unindented and stripped.startswith(("[OS Desktop State]", "[OS Δ]", "[OS: ", "[Playbook Hints]"))
            ):
                in_tool = False
                out_lines.append(raw_line)
            elif unindented and (
                stripped.startswith((
                    "Use the recalled operations and attached historical screenshots above",
                    "Use the command result above to decide whether the goal is now complete",
                ))
                or (near_tail and stripped.startswith(_TOOL_TRAILING_INSTRUCTION_PREFIXES))
            ):
                in_tool = False
            continue
        out_lines.append(raw_line)
    return "\n".join(out_lines)


def _extract_inline_header_seq(text: str) -> str:
    if not text:
        return ""
    for raw_line in text.splitlines():
        stripped = raw_line.strip()
        if stripped.startswith(("[BASH TOOL RESULT]", "[RECALLED HISTORY FROM", "Recalled excerpts from ")):
            break
        m_inline = _INLINE_SCREENSHOT_SEQ_RE.match(stripped)
        if m_inline:
            return m_inline.group(1)
    return ""


def _extract_turn_seq_label(turn: Any, text: str) -> str:
    frame = getattr(turn, "frame", None)
    extra_frames = getattr(turn, "extra_frames", None) or []
    if frame is not None and extra_frames:
        return f"{getattr(frame, 'seq', '?')}..{getattr(extra_frames[-1], 'seq', '?')}"
    if frame is not None:
        return str(getattr(frame, "seq", "?"))
    non_tool_txt = _strip_tool_output_sections(text or "")
    m_arch = _ARCHIVED_IMG_SEQ_RE.search(non_tool_txt)
    if m_arch:
        return _normalize_seq_span(m_arch.group(1))
    return _extract_inline_header_seq(non_tool_txt)


def _extract_turn_seq_ints(turn: Any) -> list[int]:
    ints: list[int] = []
    t_frames = turn.all_frames() if hasattr(turn, "all_frames") else ([turn.frame] if getattr(turn, "frame", None) is not None else [])
    for fr in t_frames:
        seq_val = getattr(fr, "seq", None)
        if isinstance(seq_val, int) and not isinstance(seq_val, bool):
            ints.append(seq_val)
        elif seq_val is not None:
            ints.extend(_parse_seq_ints(str(seq_val)))
    non_tool_txt = _strip_tool_output_sections(str(getattr(turn, "text", "") or ""))
    for m_arch in _ARCHIVED_IMG_SEQ_RE.finditer(non_tool_txt):
        ints.extend(_parse_seq_ints(m_arch.group(1)))
    if not ints:
        inline_seq = _extract_inline_header_seq(non_tool_txt)
        if inline_seq:
            ints.extend(_parse_seq_ints(inline_seq))
    return ints


def strip_deimaged_user_boilerplate(text: str, *, archived_seqs: str | None = None) -> str:
    """Strip repeated fixed mode/resolution/instruction boilerplate from an older de-imaged `user` turn.

    Preserves 100% of user goals/requests, step numbers, executed actions & results, feedback/diff warnings,
    planner directives, OS state/deltas, Playbook hints, recalled history/bash outputs, and archived seq markers
    with direct `recall_history seq A-B` pointers.
    """
    eff_seqs = (archived_seqs or "").strip()
    if not text:
        return _format_archived_img_marker(eff_seqs) if eff_seqs else ""

    non_tool_in = _strip_tool_output_sections(text)
    if not eff_seqs and "[archived img seq=" not in non_tool_in:
        eff_seqs = _extract_inline_header_seq(non_tool_in)

    kept: list[str] = []
    in_tool_output = False
    saw_turn_archived_marker = False

    raw_lines = text.splitlines()
    tail_start = max(0, len(raw_lines) - 6)
    for idx, raw_line in enumerate(raw_lines):
        stripped = raw_line.strip()
        if not stripped:
            if in_tool_output and kept and kept[-1] != "":
                kept.append("")
            continue

        if stripped.startswith(("[BASH TOOL RESULT]", "[RECALLED HISTORY FROM", "Recalled excerpts from ")):
            in_tool_output = True
            kept.append(raw_line)
            continue

        if in_tool_output:
            unindented = bool(raw_line) and not raw_line[0].isspace()
            near_tail = idx >= tail_start
            is_tail_marker = (
                bool(_ARCHIVED_IMG_SEQ_LINE_RE.match(stripped))
                and "(recall_history seq " in stripped.lower()
            )
            if is_tail_marker or (
                unindented and stripped.startswith(("[OS Desktop State]", "[OS Δ]", "[OS: ", "[Playbook Hints]"))
            ):
                in_tool_output = False
            elif unindented and (
                stripped.startswith((
                    "Use the recalled operations and attached historical screenshots above",
                    "Use the command result above to decide whether the goal is now complete",
                ))
                or (near_tail and stripped.startswith(_TOOL_TRAILING_INSTRUCTION_PREFIXES))
            ):
                in_tool_output = False
                continue
            else:
                kept.append(raw_line)
                continue

        m_arch_line = _ARCHIVED_IMG_SEQ_LINE_RE.match(stripped)
        if m_arch_line:
            saw_turn_archived_marker = True
            kept.append(_format_archived_img_marker(m_arch_line.group(1).strip()))
            continue

        m_ts_mode = _LEADING_TS_MODE_RE.match(stripped)
        if m_ts_mode:
            kept.append(m_ts_mode.group(1))
            continue
        if _PURE_MODE_RE.match(stripped):
            continue
        if stripped.startswith(_STAGE1_BOILERPLATE_PREFIXES):
            continue

        kept.append(raw_line)

    while kept and kept[-1] == "":
        kept.pop()

    out = "\n".join(kept).strip()
    if eff_seqs and not saw_turn_archived_marker:
        marker = _format_archived_img_marker(eff_seqs)
        out = f"{out}\n{marker}" if out else marker

    if not out:
        return text.strip()
    return out


def _summarize_assistant_turn_body(raw_text: str) -> str:
    """Extract slow-brain reflection conclusion (zero JSON boilerplate) or fast action command lines."""
    txt = (raw_text or "").strip()
    if not txt:
        return "(empty)"

    if "{" in txt and (
        "task_completed" in txt
        or "should_continue" in txt
        or "next_action_plan" in txt
        or "remaining_active_watches" in txt
    ):
        obj: dict[str, Any] | None = None
        cand = txt
        if cand.startswith("```"):
            cand = re.sub(r"^```(?:json)?\s*|\s*```$", "", cand, flags=re.IGNORECASE).strip()
        try:
            parsed = json.loads(cand)
            if isinstance(parsed, dict):
                obj = parsed
        except Exception:
            decoder = json.JSONDecoder()
            pos = cand.find("{")
            while pos >= 0:
                try:
                    parsed, _ = decoder.raw_decode(cand, pos)
                    if isinstance(parsed, dict):
                        obj = parsed
                        break
                except Exception:
                    pos = cand.find("{", pos + 1)

        if isinstance(obj, dict):
            if "remaining_active_watches" in obj or "resolved_items" in obj:
                rem = obj.get("remaining_active_watches") or []
                keep = bool(obj.get("should_keep_watching", bool(rem)))
                rem_txt = "; ".join(str(x) for x in rem[:3]) if isinstance(rem, list) else str(rem)
                return f"[Watch Cleanup: keep={keep}] {rem_txt}".strip()

            done = bool(obj.get("task_completed", False))
            cont = bool(obj.get("should_continue", False))
            plan_val = obj.get("next_action_plan", "")
            if isinstance(plan_val, list):
                plan_str = "; ".join(str(x).strip() for x in plan_val if str(x).strip())
            else:
                plan_str = re.sub(r"\s+", " ", str(plan_val or "").strip())

            if done:
                return f"[Slow Reflect: completed] {plan_str}".strip() if plan_str else "[Slow Reflect: completed]"
            if not cont:
                return f"[Slow Reflect: paused] {plan_str}".strip() if plan_str else "[Slow Reflect: paused]"
            return f"[Slow Reflect: continue] {plan_str}".strip() if plan_str else "[Slow Reflect: continue]"

    lines = [
        re.sub(r"\s+", " ", ln.strip())
        for ln in txt.splitlines()
        if ln.strip() and not ln.strip().startswith("```")
    ]
    return " ; ".join(lines) if lines else re.sub(r"\s+", " ", txt)


_USER_SECTION_BREAK_PREFIXES = (
    "Immediate User Instruction:",
    "Execution Rules:",
    "Overall Goal:",
    "Initial screenshot",
    "Post-action screenshot",
    "Screenshot resolution:",
    "Coordinates:",
    "Step:",
    "Previous action:",
    "Actions executed:",
    "Active plan",
    "Execute the planner",
    "[OS ",
    "[Playbook",
    "[Action Feedback]",
    "[Screen Diff]",
    "WARNING:",
    "[3-Strike",
    "[BASH",
    "[RECALLED",
    "Recalled excerpts",
    "Goal:",
    "Trigger:",
    "User Guidance / Preferences:",
    "User request",
    "New user request",
    "Partial utterance so far:",
    "Partial user speech:",
    "[USER STOPPED TASK",
    "[SYSTEM NOTICE]",
    "[SYSTEM CONTINUATION]",
)


def _summarize_user_turn_body_ex(raw_text: str) -> tuple[str, bool]:
    """Extract user instruction, action & ok/error result, feedback, and planner directive without boilerplate."""
    if not raw_text:
        return "(empty)", False

    req_parts: list[str] = []
    guidance_items: list[str] = []
    act_parts: list[str] = []
    plan_parts: list[str] = []
    goal_parts: list[str] = []
    other_parts: list[str] = []

    exec_items: list[str] = []
    tool_lines: list[str] = []
    active_section = ""  # "" | "actions" | "os_desktop" | "bash" | "recall" | "user_guidance" | "user_req_cont"

    def _flush_guidance() -> None:
        if guidance_items:
            req_parts.append("User Guidance: " + "; ".join(guidance_items))
            guidance_items.clear()

    for raw_ln in raw_text.splitlines():
        ln = raw_ln.strip()
        if not ln:
            continue

        m_ts_mode = _LEADING_TS_MODE_RE.match(ln)
        if m_ts_mode:
            if active_section in ("user_guidance", "user_req_cont"):
                _flush_guidance()
                active_section = ""
            continue
        if _PURE_MODE_RE.match(ln):
            if active_section in ("user_guidance", "user_req_cont"):
                _flush_guidance()
                active_section = ""
            continue
        if ln.startswith("Timestamp:") or _STEP_LINE_RE.match(ln):
            if active_section in ("user_guidance", "user_req_cont"):
                _flush_guidance()
                active_section = ""
            continue
        if _ARCHIVED_IMG_SEQ_LINE_RE.match(ln):
            if active_section in ("user_guidance", "user_req_cont"):
                _flush_guidance()
                active_section = ""
            continue
        if _GOAL_RULE_ITEM_RE.match(ln):
            if active_section in ("user_guidance", "user_req_cont"):
                _flush_guidance()
                active_section = ""
            continue

        if active_section == "user_guidance":
            if (
                ln.startswith(_USER_SECTION_BREAK_PREFIXES)
                or ln.startswith("[PERSISTENT GOAL")
                or ln.startswith(_STAGE1_BOILERPLATE_PREFIXES)
                or ln.startswith(_TOOL_TRAILING_INSTRUCTION_PREFIXES)
            ):
                _flush_guidance()
                active_section = ""
            else:
                item_g = ln[2:].strip() if ln.startswith("- ") else ln
                if item_g:
                    guidance_items.append(item_g)
                continue

        if active_section == "user_req_cont":
            if (
                ln.startswith(_USER_SECTION_BREAK_PREFIXES)
                or ln.startswith("[PERSISTENT GOAL")
                or ln.startswith(_STAGE1_BOILERPLATE_PREFIXES)
                or ln.startswith(_TOOL_TRAILING_INSTRUCTION_PREFIXES)
            ):
                active_section = ""
            else:
                safe_ln = ln.replace(" | ", " ｜ ")
                if req_parts:
                    req_parts[-1] = f"{req_parts[-1]} {safe_ln}".strip()
                else:
                    req_parts.append(safe_ln)
                continue

        if ln == "[OS Desktop State]":
            active_section = "os_desktop"
            continue
        if active_section == "os_desktop":
            if ln.startswith(("- Foreground:", "- Background windows:")):
                continue
            active_section = ""

        if ln.startswith("[Playbook Hints]"):
            continue

        if ln == "Actions executed:":
            active_section = "actions"
            continue
        if active_section == "actions":
            if ln.startswith("- "):
                m_item = _ACTION_EXEC_ITEM_RE.match(ln)
                item_txt = m_item.group(1).strip() if m_item else ln[2:].strip()
                if item_txt:
                    exec_items.append(item_txt)
                continue
            active_section = ""

        if ln.startswith("[BASH TOOL RESULT]"):
            active_section = "bash"
            continue
        if ln.startswith(("[RECALLED HISTORY FROM", "Recalled excerpts from ")):
            active_section = "recall"
            continue

        if active_section in ("bash", "recall"):
            if ln.startswith(_TOOL_TRAILING_INSTRUCTION_PREFIXES):
                active_section = ""
                continue
            if ln.startswith(("[OS Δ]", "[OS: ")):
                active_section = ""
            else:
                if len(tool_lines) < 3:
                    tool_lines.append(ln)
                continue

        if ln.startswith(_STAGE1_BOILERPLATE_PREFIXES):
            continue
        if ln.startswith(_TOOL_TRAILING_INSTRUCTION_PREFIXES):
            continue

        # Classify high-SNR lines into priority buckets
        if ln.startswith("User Guidance / Preferences:"):
            inline_g = ln.split(":", 1)[1].strip()
            if inline_g:
                guidance_items.append(inline_g)
            active_section = "user_guidance"
            continue
        if ln.startswith((
            "User request",
            "New user request",
            "Overall Goal:",
            "Immediate User Instruction:",
            "Partial utterance so far:",
            "Partial user speech:",
            "[USER STOPPED TASK",
            "[SYSTEM NOTICE]",
            "[SYSTEM CONTINUATION]",
        )):
            if "[PERSISTENT GOAL" in ln:
                cleaned_req = re.sub(r"\[PERSISTENT GOAL[^\]]*\]\s*", "", ln).strip()
                if cleaned_req and cleaned_req.lower() not in ("user request (text):", "new user request (text):"):
                    req_parts.append(cleaned_req.replace(" | ", " ｜ "))
                    active_section = "user_req_cont"
                else:
                    active_section = (
                        "user_req_cont"
                        if ln.startswith((
                            "User request",
                            "New user request",
                            "Overall Goal:",
                            "Partial utterance so far:",
                            "Partial user speech:",
                        ))
                        else ""
                    )
            else:
                req_parts.append(ln.replace(" | ", " ｜ "))
                if ln.startswith((
                    "User request",
                    "New user request",
                    "Immediate User Instruction:",
                    "Overall Goal:",
                    "Partial utterance so far:",
                    "Partial user speech:",
                )):
                    active_section = "user_req_cont"
        elif ln.startswith("[PERSISTENT GOAL"):
            continue
        elif ln.startswith("Previous action:"):
            compact_prev = _CROSSHAIR_TAIL_RE.sub(r" @(\1)", ln)
            act_parts.append(compact_prev)
        elif ln.startswith(("[Action Feedback]", "WARNING:", "[3-Strike No-Effect Guard]")):
            act_parts.append(ln)
        elif ln.startswith("[Screen Diff]"):
            if "WARNING:" in ln:
                act_parts.append(ln)
        elif ln.startswith("Execute the planner's next_action_plan:"):
            plan_txt = ln.split(":", 1)[1].strip()
            if plan_txt:
                plan_parts.append(f"Plan: {plan_txt}")
        elif ln.startswith("Active plan from planner:"):
            plan_txt = ln.split(":", 1)[1].strip()
            if plan_txt:
                plan_parts.append(f"Plan: {plan_txt}")
        elif ln.startswith("Goal:"):
            g_val = ln[5:].strip()
            if g_val.startswith("[PERSISTENT GOAL"):
                continue
            if g_val:
                goal_parts.append(g_val)
        elif ln.startswith("Trigger:"):
            trig = ln.split(":", 1)[1].split("(", 1)[0].strip()
            if trig:
                other_parts.append(f"Trigger: {trig}")
        else:
            other_parts.append(ln)

    _flush_guidance()
    if exec_items:
        act_parts.insert(0, "Actions: " + "; ".join(exec_items))
    if tool_lines:
        prefix = "Bash: " if "[BASH TOOL RESULT]" in raw_text else "Recalled: "
        act_parts.append(prefix + " / ".join(tool_lines))

    ordered: list[str] = []
    ordered.extend(req_parts)
    ordered.extend(act_parts)
    ordered.extend(plan_parts)
    ordered.extend(other_parts)

    if goal_parts and not req_parts:
        g_txt = goal_parts[0]
        if ordered and len(g_txt) > 60:
            g_txt = g_txt[:57] + "..."
        ordered.append(f"Goal: {g_txt}")

    if not ordered:
        fallback = re.sub(r"\s+", " ", raw_text.strip())
        return fallback, False

    return re.sub(r"\s+", " ", " | ".join(ordered)).strip(), bool(req_parts)


def _summarize_user_turn_body(raw_text: str) -> str:
    body, _ = _summarize_user_turn_body_ex(raw_text)
    return body


def compact_turn_snippet_high_snr(turn: Any) -> str:
    """High-SNR replacement for upstream `_compact_turn_snippet` without 160-char boilerplate truncation."""
    role = str(getattr(turn, "role", "user") or "user")
    raw_text = str(getattr(turn, "text", "") or "")
    ts_str = _format_turn_ts(getattr(turn, "ts", None))
    seq_label = _extract_turn_seq_label(turn, raw_text)
    img_tag = f" [img seq={seq_label}]" if seq_label else ""

    has_user_req = False
    if role == "assistant":
        body = _summarize_assistant_turn_body(raw_text)
    else:
        body, has_user_req = _summarize_user_turn_body_ex(raw_text)

    body = re.sub(r"\s+", " ", body).strip()
    cap = MAX_USER_REQ_SNIPPET_BODY_CHARS if has_user_req else MAX_SNIPPET_BODY_CHARS
    if len(body) > cap:
        body = body[: cap - 3] + "..."

    return f"- [{ts_str}] ({role}){img_tag}: {body}"


def _strip_clause_noise(raw_line: str) -> str:
    s = re.sub(r"\s+", " ", (raw_line or "").strip())
    if not s:
        return ""
    s = _SNIPPET_PREFIX_RE.sub("", s).strip()
    s = _BLOCK_TAG_PREFIX_RE.sub("", s).strip()
    return s


def _extract_clauses_from_line(raw_line: str, *, split_semicolons: bool = False) -> list[str]:
    cleaned = _strip_clause_noise(raw_line)
    if not cleaned:
        return []
    if split_semicolons:
        parts = [p.strip() for p in re.split(r"\s*(?:\||[；;])\s*", cleaned) if p.strip()]
    else:
        parts = [p.strip() for p in cleaned.split(" | ") if p.strip()]
    non_goal = [p for p in parts if not p.startswith("Goal:")]
    return non_goal if non_goal else parts


def _classify_clause_priority(clause: str) -> int:
    """Classify a snippet clause: 0=KEEP_USER, 1=KEEP_ERROR, 2=KEEP_MILESTONE, 3=DROP_ROUTINE."""
    if not clause:
        return 3
    s = clause.strip()
    low = s.lower()
    if low.startswith(_P0_USER_PREFIXES):
        return 0
    if low.startswith(_NON_USER_SYSTEM_OR_ACTION_PREFIXES):
        for marker in _P1_ERROR_MARKERS:
            if marker.lower() in low:
                return 1
        if "bash:" in low and any(tok in low for tok in ("exit=1", "exit=2", "exit=-", "traceback", "error:", "failed")):
            return 1
        if low.startswith(("plan:", "[user stopped task", "[system notice]", "[system continuation]", "important:")):
            return 2
        for marker in _P2_MILESTONE_MARKERS:
            if marker.lower() in low:
                return 2
        return 3
    for marker in _P1_ERROR_MARKERS:
        if marker.lower() in low:
            return 1
    if "bash:" in low and any(tok in low for tok in ("exit=1", "exit=2", "exit=-", "traceback", "error:", "failed")):
        return 1
    if any(kw in s for kw in _P0_DISTILLED_PROHIBITION_KEYWORDS):
        return 0
    for marker in _P2_MILESTONE_MARKERS:
        if marker.lower() in low:
            return 2
    return 3


def _normalize_dedup_key(clause: str) -> str:
    return re.sub(r"\s+", " ", _ERR_COUNT_TAIL_RE.sub("", clause.strip())).lower()


def _error_family_key(clause: str) -> str:
    base = _ERR_COUNT_TAIL_RE.sub("", clause.strip()).lower()
    return _DIGITS_RE.sub("#", re.sub(r"\s+", " ", base))


def _extract_existing_count(clause: str) -> tuple[str, int]:
    m = _ERR_COUNT_TAIL_RE.search(clause.strip())
    if m:
        return clause[: m.start()].strip(), max(1, int(m.group(1)))
    return clause.strip(), 1


def _collect_keep_drop_buckets(lines: list[str]) -> tuple[list[str], list[str], list[str], list[str]]:
    """Classify lines into deduplicated `(p0_user, p1_err, p2_milestone, p3_routine)` lists."""
    p0_out: list[str] = []
    p0_seen: set[str] = set()

    # Maintain error-family order: dict[family_key -> [first_sample, latest_sample, count]]
    p1_families: dict[str, list[Any]] = {}

    p2_out: list[str] = []
    p2_seen: set[str] = set()

    p3_out: list[str] = []
    p3_seen: set[str] = set()

    for raw_ln in lines:
        for ln in str(raw_ln or "").splitlines():
            s_ln = ln.strip()
            if not s_ln:
                continue
            # Preserve already-tagged line priority hint before splitting.
            line_tag_prio: int | None = None
            if s_ln.startswith("- [User]"):
                line_tag_prio = 0
            elif s_ln.startswith("- [DeadEnd/Err]"):
                line_tag_prio = 1
            elif s_ln.startswith("- [Milestone]"):
                line_tag_prio = 2

            for clause in _extract_clauses_from_line(s_ln):
                prio = _classify_clause_priority(clause)
                if line_tag_prio is not None and prio == 3:
                    prio = line_tag_prio
                if prio == 0:
                    k = _normalize_dedup_key(clause)
                    if k and k not in p0_seen:
                        p0_seen.add(k)
                        p0_out.append(clause)
                elif prio == 1:
                    core, cnt = _extract_existing_count(clause)
                    fk = _error_family_key(core)
                    if fk in p1_families:
                        p1_families[fk][1] = core
                        p1_families[fk][2] += cnt
                    else:
                        p1_families[fk] = [core, core, cnt]
                elif prio == 2:
                    k = _normalize_dedup_key(clause)
                    if k and k not in p2_seen:
                        p2_seen.add(k)
                        p2_out.append(clause)
                else:
                    k = _normalize_dedup_key(clause)
                    if k and k not in p3_seen:
                        p3_seen.add(k)
                        p3_out.append(clause)

    p1_out: list[str] = []
    for first_sample, latest_sample, count in p1_families.values():
        if count > 1:
            p1_out.append(f"{latest_sample} (x{count})")
        else:
            p1_out.append(first_sample)

    return p0_out, p1_out, p2_out, p3_out


def _build_tier1_deterministic_summary(raw_snippets: list[str], *, max_chars: int) -> str:
    """Build a compact high-SNR Tier-1 summary strictly within `max_chars`."""
    budget = max(160, int(max_chars))
    p0_list, p1_list, p2_list, p3_list = _collect_keep_drop_buckets(raw_snippets)

    selected: list[str] = []
    used = 0

    def _try_add(line: str, *, force: bool = False) -> bool:
        nonlocal used
        cost = len(line) + (1 if selected else 0)
        if not force and used + cost > budget:
            return False
        selected.append(line)
        used += cost
        return True

    # P0: user requests / rules / prohibitions with soft cap so P1/P2 always retain room.
    p0_budget = max(120, int(budget * (0.80 if len(p0_list) == 1 else 0.62)))
    if p0_list:
        p0_lines: list[str] = []
        p0_used = 0
        first_p0 = f"- [User] {p0_list[0]}"
        if len(first_p0) > p0_budget:
            first_p0 = first_p0[: max(12, p0_budget - 3)].rstrip() + "..."
        p0_lines.append(first_p0)
        p0_used = len(first_p0)
        extra_p0: list[str] = []
        for item in reversed(p0_list[1:]):
            cand = f"- [User] {item}"
            cost = len(cand) + 1
            if p0_used + cost <= p0_budget:
                extra_p0.append(cand)
                p0_used += cost
        extra_p0.reverse()
        p0_lines.extend(extra_p0)
        for line in p0_lines:
            _try_add(line, force=True)

    # P1: deduplicated early & latest errors/dead-ends.
    for item in p1_list:
        _try_add(f"- [DeadEnd/Err] {item}")

    # P2: keep newest milestones/conclusions first when space is tight, then display chronologically.
    kept_p2: list[str] = []
    rem = budget - used
    p2_used = 0
    for item in reversed(p2_list):
        line = f"- [Milestone] {item}"
        cost = len(line) + (1 if (selected or kept_p2) else 0)
        if p2_used + cost > rem:
            continue
        kept_p2.append(line)
        p2_used += cost
    kept_p2.reverse()
    for line in kept_p2:
        selected.append(line)
        used += len(line) + (1 if len(selected) > 1 else 0)

    # P3: only fill remaining budget with most recent routine lines when P0/P1/P2 are sparse.
    if not p0_list and not p1_list and not p2_list:
        kept_p3: list[str] = []
        p3_used = 0
        rem = budget - used
        for item in reversed(p3_list):
            line = f"- {item}"
            cost = len(line) + (1 if (selected or kept_p3) else 0)
            if p3_used + cost > rem:
                break
            kept_p3.append(line)
            p3_used += cost
        kept_p3.reverse()
        selected.extend(kept_p3)
    elif used < budget - 100 and len(p3_list) > 0:
        tail_line = f"- {p3_list[-1]}"
        _try_add(tail_line)

    out = "\n".join(selected).strip()
    if not out and raw_snippets:
        out = raw_snippets[-1][:budget]
    return out


def _collect_tier2_source_lines(blocks_to_merge: list[FoldBlock]) -> list[str]:
    """Gather P0/P1/P2 source lines across blocks for Tier-2 promotion (preserving distilled summaries)."""
    lines: list[str] = []
    for blk in blocks_to_merge:
        if blk.distilled and blk.summary.strip():
            sum_low = blk.summary.lower()
            seen_p0_norms: set[str] = set()
            seen_err_fams: set[str] = set()
            seen_err_codes: set[str] = set(re.findall(r"err\([^)]+\)", sum_low))
            for ln in blk.summary.splitlines():
                for clause in _extract_clauses_from_line(ln, split_semicolons=True):
                    prio = _classify_clause_priority(clause)
                    if prio == 0:
                        seen_p0_norms.add(_normalize_dedup_key(clause))
                        lines.append(f"- [User] {clause}")
                    elif prio == 1:
                        core, _ = _extract_existing_count(clause)
                        seen_err_fams.add(_error_family_key(core))
                        lines.append(f"- [DeadEnd/Err] {clause}")
                    else:
                        lines.append(f"- [Milestone] {clause}")
            # Backstop from raw_snippets ONLY for P0/P1 not already covered in blk.summary.
            for sn in blk.raw_snippets:
                for clause in _extract_clauses_from_line(sn):
                    prio = _classify_clause_priority(clause)
                    if prio == 0:
                        nk = _normalize_dedup_key(clause)
                        tail_txt = clause.split(":", 1)[-1].strip().lower()
                        if nk not in seen_p0_norms and not (len(tail_txt) >= 6 and tail_txt in sum_low):
                            seen_p0_norms.add(nk)
                            lines.append(f"- [User] {clause}")
                    elif prio == 1:
                        core, _ = _extract_existing_count(clause)
                        fk = _error_family_key(core)
                        codes = set(re.findall(r"err\([^)]+\)", core.lower()))
                        if fk not in seen_err_fams and not (codes and codes.issubset(seen_err_codes)):
                            seen_err_fams.add(fk)
                            seen_err_codes.update(codes)
                            lines.append(f"- [DeadEnd/Err] {clause}")
        else:
            if blk.raw_snippets:
                lines.extend(blk.raw_snippets)
            elif blk.summary.strip():
                lines.extend(ln.strip() for ln in blk.summary.splitlines() if ln.strip())
    return lines


def _build_tier2_deterministic_summary(blocks_to_merge: list[FoldBlock], *, target_chars: int = DEFAULT_TIER2_TARGET_CHARS) -> str:
    """Merge multiple blocks into a single high-density Tier-2 milestone summary (`~500-800` chars).

    Reserves room for P0 user instructions/constraints (soft-capped so P1/P2 never starve), then unique P1
    error/dead-end families (earliest unique preserved + loop errors collapsed), then key P2 milestones.
    Routine P3 pixel click logs are strictly dropped.
    """
    budget = max(220, int(target_chars))
    source_lines = _collect_tier2_source_lines(blocks_to_merge)
    p0_list, p1_list, p2_list, _ = _collect_keep_drop_buckets(source_lines)

    selected: list[str] = []
    used = 0

    def _add(line: str, *, force: bool = False) -> bool:
        nonlocal used
        cost = len(line) + (1 if selected else 0)
        if not force and used + cost > budget:
            return False
        selected.append(line)
        used += cost
        return True

    # 1. P0 user instructions / constraints (soft-capped so P1/P2 retain guaranteed space).
    p0_budget = max(120, int(budget * (0.80 if len(p0_list) == 1 else 0.62)))
    if p0_list:
        p0_lines: list[str] = []
        p0_used = 0
        first_p0 = f"- [User] {p0_list[0]}"
        if len(first_p0) > p0_budget:
            first_p0 = first_p0[: max(12, p0_budget - 3)].rstrip() + "..."
        p0_lines.append(first_p0)
        p0_used = len(first_p0)
        extra_p0: list[str] = []
        for item in reversed(p0_list[1:]):
            cand = f"- [User] {item}"
            cost = len(cand) + 1
            if p0_used + cost <= p0_budget:
                extra_p0.append(cand)
                p0_used += cost
        extra_p0.reverse()
        p0_lines.extend(extra_p0)
        for line in p0_lines:
            _add(line, force=True)

    # 2. Unique P1 dead-ends/errors (earliest unique first; repeated families already collapsed).
    for item in p1_list:
        if not _add(f"- [DeadEnd/Err] {item}"):
            if len(item) > 96:
                _add(f"- [DeadEnd/Err] {item[:93]}...")

    # 3. Key P2 milestones (keep latest milestones when constrained, rendered chronologically).
    if p2_list and used < budget:
        rem = budget - used
        kept_p2: list[str] = []
        p2_used = 0
        for item in reversed(p2_list):
            compact_item = item if len(item) <= 130 else item[:127] + "..."
            line = f"- [Milestone] {compact_item}"
            cost = len(line) + (1 if (selected or kept_p2) else 0)
            if p2_used + cost > rem:
                continue
            kept_p2.append(line)
            p2_used += cost
        kept_p2.reverse()
        selected.extend(kept_p2)

    out = "\n".join(selected).strip()
    if not out:
        fallback = [blk.summary.strip() for blk in blocks_to_merge if blk.summary.strip()]
        out = " ; ".join(fallback)[:budget]
    return out


def _build_tier2_raw_snippets(blocks_to_merge: list[FoldBlock]) -> list[str]:
    """Retain compact source lines (<= 80) for subsequent async Slow-Brain refinement."""
    source_lines = _collect_tier2_source_lines(blocks_to_merge)
    p0_list, p1_list, p2_list, _ = _collect_keep_drop_buckets(source_lines)
    out: list[str] = []
    out.extend(f"- [User] {x}" for x in p0_list)
    out.extend(f"- [DeadEnd/Err] {x}" for x in p1_list)
    rem_slots = max(0, MAX_TIER2_SOURCE_SNIPPETS - len(out))
    if rem_slots > 0 and p2_list:
        out.extend(f"- [Milestone] {x}" for x in p2_list[-rem_slots:])
    return out[:MAX_TIER2_SOURCE_SNIPPETS] if len(p0_list) + len(p1_list) < MAX_TIER2_SOURCE_SNIPPETS else out[: max(MAX_TIER2_SOURCE_SNIPPETS, len(p0_list))]


def _ensure_fold_state(mem: Any) -> list[FoldBlock]:
    blocks = getattr(mem, "_pf_fold_blocks", None)
    if not isinstance(blocks, list):
        blocks = []
        setattr(mem, "_pf_fold_blocks", blocks)
    if not isinstance(getattr(mem, "_pf_next_block_id", None), int):
        setattr(mem, "_pf_next_block_id", 1)
    return blocks


def _alloc_block_id(mem: Any) -> int:
    _ensure_fold_state(mem)
    bid = int(getattr(mem, "_pf_next_block_id", 1))
    setattr(mem, "_pf_next_block_id", bid + 1)
    return bid


def _rendered_blocks_len(blocks: list[FoldBlock]) -> int:
    if not blocks:
        return 0
    return len("\n".join(b.render() for b in blocks))


def _sync_archived_lines_from_blocks(mem: Any) -> None:
    blocks = _ensure_fold_state(mem)
    lines: list[str] = []
    for blk in blocks:
        lines.extend(blk.render().splitlines())
    mem._archived_lines = lines


def _chunk_evicted_turns(evicted_objs: list[Any]) -> list[list[Any]]:
    n = len(evicted_objs)
    if n == 0:
        return []
    if n <= SINGLE_TIER1_BATCH_THRESHOLD:
        return [list(evicted_objs)]
    chunks: list[list[Any]] = []
    for start in range(0, n, MAX_TURNS_PER_TIER1_BLOCK):
        chunks.append(list(evicted_objs[start : start + MAX_TURNS_PER_TIER1_BLOCK]))
    if len(chunks) >= 2 and len(chunks[-1]) < MIN_TAIL_CHUNK_TURNS:
        chunks[-2].extend(chunks[-1])
        chunks.pop()
    return chunks


def _append_evicted_turns_as_tier1_blocks(
    mem: Any,
    evicted_objs: list[Any],
    *,
    max_summary_chars: int,
) -> list[FoldBlock]:
    """Fold ONLY newly evicted turns into immutable Tier-1 FoldBlock(s) ("Fold Once")."""
    if not evicted_objs:
        return []
    blocks = _ensure_fold_state(mem)
    max_chars = max(400, int(max_summary_chars))
    blocks_budget = max(200, max_chars - len(SUMMARY_HEADER) - 1)
    tier1_budget = min(960, max(220, int(blocks_budget * 0.24)))

    created: list[FoldBlock] = []
    for chunk in _chunk_evicted_turns(evicted_objs):
        ts_vals = [float(getattr(t, "ts", 0.0) or time.time()) for t in chunk]
        ts_start = _format_turn_ts(min(ts_vals))
        ts_end = _format_turn_ts(max(ts_vals))
        seq_ints: list[int] = []
        raw_snippets: list[str] = []
        for t in chunk:
            seq_ints.extend(_extract_turn_seq_ints(t))
            raw_snippets.append(compact_turn_snippet_high_snr(t))
        seq_start = min(seq_ints) if seq_ints else None
        seq_end = max(seq_ints) if seq_ints else None
        summary = _build_tier1_deterministic_summary(raw_snippets, max_chars=tier1_budget)
        blk = FoldBlock(
            block_id=_alloc_block_id(mem),
            tier=1,
            ts_start=ts_start,
            ts_end=ts_end,
            seq_start=seq_start,
            seq_end=seq_end,
            turn_count=len(chunk),
            summary=summary,
            raw_snippets=raw_snippets,
            distilled=False,
        )
        blocks.append(blk)
        created.append(blk)

    _sync_archived_lines_from_blocks(mem)
    return created


def _merge_sub_blocks_to_tier2(
    mem: Any,
    sub_blocks: list[FoldBlock],
    *,
    target_chars: int,
) -> FoldBlock:
    seq_starts = [b.seq_start for b in sub_blocks if b.seq_start is not None]
    seq_ends = [b.seq_end for b in sub_blocks if b.seq_end is not None]
    return FoldBlock(
        block_id=_alloc_block_id(mem),
        tier=2,
        ts_start=sub_blocks[0].ts_start,
        ts_end=sub_blocks[-1].ts_end,
        seq_start=min(seq_starts) if seq_starts else None,
        seq_end=max(seq_ends) if seq_ends else None,
        turn_count=sum(b.turn_count for b in sub_blocks),
        summary=_build_tier2_deterministic_summary(sub_blocks, target_chars=target_chars),
        raw_snippets=_build_tier2_raw_snippets(sub_blocks),
        distilled=False,
    )


def _trim_single_block_to_budget(blk: FoldBlock, *, blocks_budget: int) -> bool:
    hdr = blk.header()
    body_budget = max(16, blocks_budget - len(hdr) - 1)
    if len(blk.summary) <= body_budget:
        return False
    p0_lines: list[str] = []
    other_lines: list[str] = []
    for ln in blk.summary.splitlines():
        s = ln.strip()
        if not s:
            continue
        if s.startswith("- [User]") or _classify_clause_priority(_strip_clause_noise(s)) == 0:
            p0_lines.append(s)
        else:
            other_lines.append(s)
    kept = list(p0_lines)
    used = len("\n".join(kept))
    for s in other_lines:
        cost = len(s) + (1 if kept else 0)
        if used + cost <= body_budget:
            kept.append(s)
            used += cost
    text = "\n".join(kept).strip()
    if len(text) > body_budget:
        text = (text[: max(1, body_budget - 3)].rstrip() + "...") if body_budget >= 8 else text[:body_budget]
    changed = text != blk.summary
    blk.summary = text
    return changed


def _promote_fold_blocks_pagoda(
    mem: Any,
    *,
    max_summary_chars: int,
    tier1_threshold: int = TIER1_PROMOTION_THRESHOLD,
) -> bool:
    """Promote earliest Tier-1 blocks into Tier-2 milestones (never FIFO head-drop)."""
    blocks = _ensure_fold_state(mem)
    if not blocks:
        return False

    max_chars = max(400, int(max_summary_chars))
    blocks_budget = max(200, max_chars - len(SUMMARY_HEADER) - 1)
    tier2_target = min(DEFAULT_TIER2_TARGET_CHARS, max(220, int(blocks_budget * 0.22)))
    promoted = False

    def _first_tier1_idx() -> int:
        for i, b in enumerate(blocks):
            if b.tier == 1:
                return i
        return -1

    # Rule 1: proactive pagoda promotion when Tier-1 count reaches threshold.
    t1_count = sum(1 for b in blocks if b.tier == 1)
    if t1_count >= tier1_threshold and _rendered_blocks_len(blocks) <= blocks_budget:
        first_t1 = _first_tier1_idx()
        merge_n = min(3, t1_count)
        if first_t1 >= 0 and merge_n >= 2:
            sub = blocks[first_t1 : first_t1 + merge_n]
            merged = _merge_sub_blocks_to_tier2(mem, sub, target_chars=tier2_target)
            blocks[first_t1 : first_t1 + merge_n] = [merged]
            promoted = True

    # Rule 2: enforce strict `blocks_budget` via Tier-1 -> Tier-2, then Tier-2 -> Tier-2 merging.
    while _rendered_blocks_len(blocks) > blocks_budget:
        t1_indices = [i for i, b in enumerate(blocks) if b.tier == 1]
        t2_indices = [i for i, b in enumerate(blocks) if b.tier >= 2]
        if len(t1_indices) >= 2:
            first_t1 = t1_indices[0]
            merge_n = 3 if len(t1_indices) >= 6 else 2
            sub = blocks[first_t1 : first_t1 + merge_n]
            # Scale down target if multiple Tier-2 blocks already crowd the budget.
            eff_target = max(220, min(tier2_target, int(blocks_budget / max(2, len(t2_indices) + 2))))
            merged = _merge_sub_blocks_to_tier2(mem, sub, target_chars=eff_target)
            blocks[first_t1 : first_t1 + merge_n] = [merged]
            promoted = True
        elif len(t2_indices) >= 2:
            sub = blocks[:2]
            eff_target = max(220, min(tier2_target, int(blocks_budget / max(1, len(t2_indices)))))
            merged = _merge_sub_blocks_to_tier2(mem, sub, target_chars=eff_target)
            blocks[:2] = [merged]
            promoted = True
        elif len(blocks) >= 2:
            sub = blocks[:2]
            eff_target = max(220, min(tier2_target, blocks_budget - 96))
            merged = _merge_sub_blocks_to_tier2(mem, sub, target_chars=eff_target)
            blocks[:2] = [merged]
            promoted = True
        else:
            if _trim_single_block_to_budget(blocks[0], blocks_budget=blocks_budget):
                promoted = True
            break

    if promoted:
        _sync_archived_lines_from_blocks(mem)
    return promoted


def _render_compaction_summary_text(mem: Any, *, max_summary_chars: int) -> str:
    max_chars = max(400, int(max_summary_chars))
    blocks = _ensure_fold_state(mem)
    _promote_fold_blocks_pagoda(mem, max_summary_chars=max_chars)
    _sync_archived_lines_from_blocks(mem)
    rendered = "\n".join(b.render() for b in blocks).strip()
    summary_text = f"{SUMMARY_HEADER}\n{rendered}" if rendered else SUMMARY_HEADER
    if len(summary_text) > max_chars:
        body_budget = max(40, max_chars - len(SUMMARY_HEADER) - 1)
        p0_lines: list[str] = []
        hdr_lines: list[str] = []
        other_lines: list[str] = []
        for ln in rendered.splitlines():
            s = ln.strip()
            if not s:
                continue
            if s.startswith("[Block #"):
                hdr_lines.append(s)
            elif s.startswith("- [User]") or _classify_clause_priority(_strip_clause_noise(s)) == 0:
                p0_lines.append(s)
            else:
                other_lines.append(s)
        kept = hdr_lines[:1] + p0_lines
        used = len("\n".join(kept))
        for s in other_lines:
            cost = len(s) + (1 if kept else 0)
            if used + cost <= body_budget:
                kept.append(s)
                used += cost
        trimmed = "\n".join(kept).strip()
        if len(trimmed) > body_budget:
            trimmed = trimmed[: max(1, body_budget - 3)].rstrip() + "..."
        summary_text = f"{SUMMARY_HEADER}\n{trimmed}"
    return summary_text


def _build_compaction_pair_bounded(mem: Any) -> list[Any]:
    blocks = getattr(mem, "_pf_fold_blocks", None)
    if isinstance(blocks, list) and blocks:
        return mem._build_compaction_pair()
    orig_max_chars = int(getattr(mem.cfg, "max_summary_chars", DEFAULT_MAX_SUMMARY_CHARS) or DEFAULT_MAX_SUMMARY_CHARS)
    capped_chars = _effective_max_summary_chars(mem)
    try:
        if capped_chars != orig_max_chars:
            mem.cfg.max_summary_chars = capped_chars
        return mem._build_compaction_pair()
    finally:
        if capped_chars != orig_max_chars:
            mem.cfg.max_summary_chars = orig_max_chars


def _effective_max_summary_chars(mem: Any) -> int:
    cfg = getattr(mem, "cfg", None)
    orig_max_chars = max(
        400,
        int(getattr(cfg, "max_summary_chars", DEFAULT_MAX_SUMMARY_CHARS) or DEFAULT_MAX_SUMMARY_CHARS),
    )
    eff_max_tok = int(
        getattr(mem, "_effective_max_tokens", getattr(cfg, "max_tokens", 131072)) or 131072
    )
    if eff_max_tok > 131072 and not getattr(cfg, "_pf_explicit_max_summary_chars", False) and orig_max_chars == DEFAULT_MAX_SUMMARY_CHARS:
        orig_max_chars = min(12000, int(round(DEFAULT_MAX_SUMMARY_CHARS * (eff_max_tok / 131072.0))))
    return min(orig_max_chars, max(400, int(mem.input_budget * 0.25)))


def _has_required_memory_attrs(mem: Any) -> bool:
    return all(
        hasattr(mem, attr)
        for attr in (
            "_turns",
            "system_prompt",
            "cfg",
            "input_budget",
            "_turn_tokens",
            "_pinned_prefix_end_index",
            "_build_compaction_pair",
            "_archived_lines",
            "_evicted_turns",
            "_eviction_events",
            "_prefix_epoch",
            "_needs_prefill",
        )
    )


def _compute_keep_recent_image_steps(mem: Any) -> int:
    cfg = getattr(mem, "cfg", None)
    explicit_keep = getattr(cfg, "keep_recent_image_steps", None)
    if explicit_keep is not None:
        configured = int(explicit_keep or DEFAULT_KEEP_RECENT_IMAGE_STEPS)
    else:
        eff_max_tok = int(
            getattr(mem, "_effective_max_tokens", getattr(cfg, "max_tokens", 131072)) or 131072
        )
        if eff_max_tok > 131072:
            configured = min(24, max(DEFAULT_KEEP_RECENT_IMAGE_STEPS, int(round(DEFAULT_KEEP_RECENT_IMAGE_STEPS * (eff_max_tok / 131072.0)))))
        else:
            configured = DEFAULT_KEEP_RECENT_IMAGE_STEPS
    img_est = max(1, int(getattr(cfg, "image_token_estimate", 900) or 900))
    sample_costs: list[int] = []
    for t in reversed(getattr(mem, "_turns", []) or []):
        t_frames = t.all_frames() if hasattr(t, "all_frames") else ([t.frame] if getattr(t, "frame", None) is not None else [])
        for fr in t_frames:
            if hasattr(fr, "estimate_image_tokens"):
                sample_costs.append(max(1, int(fr.estimate_image_tokens(img_est))))
            else:
                sample_costs.append(img_est)
        if len(sample_costs) >= 8:
            break
    eff_img_cost = max(img_est, int(sum(sample_costs) / len(sample_costs))) if sample_costs else img_est
    budget = max(2048, int(getattr(mem, "input_budget", 32768) or 32768))
    sys_tok = 0
    sys_prompt = str(getattr(mem, "system_prompt", "") or "")
    if sys_prompt:
        try:
            from skydive_agent.context.memory import estimate_text_tokens

            sys_tok = int(estimate_text_tokens(sys_prompt))
        except Exception:
            sys_tok = len(sys_prompt) // 4
    target_r = float(getattr(cfg, "evict_target_ratio", 0.50) or 0.50)
    pinned_img_tok = eff_img_cost if bool(getattr(cfg, "keep_initial_frame", False)) else 0
    usable_for_imgs = max(0, int(budget * max(0.50, target_r)) - sys_tok - pinned_img_tok - 600)
    max_affordable = max(2, int(usable_for_imgs // eff_img_cost))
    return max(2, min(configured, max_affordable))


def _compute_safe_prune_limit(mem: Any) -> int:
    cfg = getattr(mem, "cfg", None)
    budget = max(2048, int(getattr(mem, "input_budget", 32768) or 32768))
    high_r = float(getattr(cfg, "evict_high_ratio", 0.90) or 0.90)
    idle_r = float(getattr(cfg, "rollover_idle_ratio", 0.85) or 0.85)
    target_r = float(getattr(cfg, "evict_target_ratio", 0.50) or 0.50)
    raw_safe_r = float(getattr(cfg, "image_prune_safe_ratio", DEFAULT_SAFE_RATIO_AFTER_PRUNE) or DEFAULT_SAFE_RATIO_AFTER_PRUNE)
    water_ceiling = min(high_r, idle_r)
    eff_safe_r = max(target_r, min(raw_safe_r, max(target_r, water_ceiling - 0.05)))
    return int(budget * eff_safe_r)


def _compute_recent_visual_cut_idx(mem: Any, *, pin_end: int) -> int:
    turns: list[Any] = mem._turns
    if len(turns) <= pin_end:
        return pin_end

    keep_recent = _compute_keep_recent_image_steps(mem)
    cfg = getattr(mem, "cfg", None)
    img_est = max(1, int(getattr(cfg, "image_token_estimate", 900) or 900))
    sample_costs: list[int] = []
    for t in reversed(turns):
        t_frames = t.all_frames() if hasattr(t, "all_frames") else ([t.frame] if getattr(t, "frame", None) is not None else [])
        for fr in t_frames:
            sample_costs.append(max(1, int(fr.estimate_image_tokens(img_est))) if hasattr(fr, "estimate_image_tokens") else img_est)
        if len(sample_costs) >= 8:
            break
    eff_img_cost = max(img_est, int(sum(sample_costs) / len(sample_costs))) if sample_costs else img_est
    safe_limit = _compute_safe_prune_limit(mem)
    sys_prompt = str(getattr(mem, "system_prompt", "") or "")
    try:
        from skydive_agent.context.memory import estimate_text_tokens

        sys_tok = int(estimate_text_tokens(sys_prompt)) if sys_prompt else 0
    except Exception:
        sys_tok = len(sys_prompt) // 4
    affordable_frames = max(2, int(max(0, safe_limit - sys_tok - 600) // max(1, eff_img_cost)))
    max_frames_cap = min(max(keep_recent, keep_recent * 2), affordable_frames)

    max_recent_user_turns = keep_recent * 2
    image_steps_seen = 0
    frames_seen = 0
    user_turns_seen = 0
    recent_cut_idx = pin_end

    for i in range(len(turns) - 1, pin_end - 1, -1):
        t = turns[i]
        if getattr(t, "tag", "") in ("compaction_summary_user", "compaction_summary_assistant"):
            continue
        if getattr(t, "role", "") == "user":
            user_turns_seen += 1
        t_frames = t.all_frames() if hasattr(t, "all_frames") else ([t.frame] if getattr(t, "frame", None) is not None else [])
        if t_frames:
            image_steps_seen += 1
            frames_seen += len(t_frames)
        if image_steps_seen >= keep_recent or frames_seen > max_frames_cap or user_turns_seen >= max_recent_user_turns:
            recent_cut_idx = i
            break

    if recent_cut_idx > pin_end and getattr(turns[recent_cut_idx], "role", "") == "assistant":
        recent_cut_idx -= 1
    return recent_cut_idx


def _stage1_prune_old_images_and_boilerplate(mem: Any, *, pin_end: int) -> bool:
    """Stage 1: Keep recent `12~15` steps' images untouched; strip older images & boilerplate after `pin_end`."""
    turns: list[Any] = mem._turns
    if len(turns) <= pin_end:
        return False

    recent_cut_idx = _compute_recent_visual_cut_idx(mem, pin_end=pin_end)
    if recent_cut_idx <= pin_end:
        return False

    changed = False
    for idx in range(pin_end, recent_cut_idx):
        t = turns[idx]
        tag = str(getattr(t, "tag", "") or "")
        if tag in ("compaction_summary_user", "compaction_summary_assistant"):
            continue

        t_frames = t.all_frames() if hasattr(t, "all_frames") else ([t.frame] if getattr(t, "frame", None) is not None else [])
        had_frames = bool(t_frames)
        seqs: str | None = None
        if had_frames:
            seqs = ",".join(str(getattr(f, "seq", "?")) for f in t_frames)
            t.frame = None
            extra = getattr(t, "extra_frames", None)
            if isinstance(extra, list):
                extra.clear()
            changed = True

        if getattr(t, "role", "") == "user":
            if had_frames or "[MODE: " in str(getattr(t, "text", "")) or "[archived img seq=" in str(getattr(t, "text", "")):
                cleaned = strip_deimaged_user_boilerplate(str(getattr(t, "text", "") or ""), archived_seqs=seqs)
                if cleaned != t.text:
                    t.text = cleaned
                    changed = True
        elif had_frames and seqs and "[archived img seq=" not in str(getattr(t, "text", "")):
            t.text = f"{t.text}\n{_format_archived_img_marker(seqs)}"
            changed = True

    return changed


def _safe_aligned_pin_end(mem: Any) -> int:
    pin_end = int(mem._pinned_prefix_end_index())
    turns = mem._turns
    if (
        0 < pin_end < len(turns)
        and getattr(turns[pin_end - 1], "role", "") == "user"
        and getattr(turns[pin_end], "role", "") == "assistant"
    ):
        if (
            getattr(turns[pin_end - 1], "pinned", False)
            and getattr(mem.cfg, "keep_initial_frame", False)
            and (pin_end + 1 < len(turns))
        ):
            pin_end += 1
        else:
            pin_end -= 1
    return max(0, min(pin_end, len(turns)))


def _run_two_stage_compaction(
    mem: Any,
    *,
    estimate_tokens_fn: Any,
    keep_tail: int,
    force_target_tokens: int | None = None,
) -> bool:
    """Execute Stage 1 (de-image + de-boilerplate older turns) and fall back to Stage 2 FoldBlock pagoda."""
    pin_end = _safe_aligned_pin_end(mem)
    stage1_changed = _stage1_prune_old_images_and_boilerplate(mem, pin_end=pin_end)

    sys_tokens = int(estimate_tokens_fn(mem.system_prompt))
    total = sys_tokens + sum(int(mem._turn_tokens(t)) for t in mem._turns)
    safe_limit = _compute_safe_prune_limit(mem)
    effective_safe_limit = int(force_target_tokens) if force_target_tokens is not None else safe_limit

    if total <= effective_safe_limit:
        if stage1_changed:
            mem._prefix_epoch += 1
            mem._needs_prefill = True
            if hasattr(mem, "_last_cached_tokens"):
                mem._last_cached_tokens = None
            return True
        return False

    # Stage 2: Pure text + kept recent images still exceed safe watermark -> evict oldest (user, assistant) pairs.
    target_ratio = float(getattr(mem.cfg, "evict_target_ratio", 0.50) or 0.50)
    target_limit = int(mem.input_budget * target_ratio)

    prev_summary_pair: list[Any] | None = None
    prev_summary_tokens = 0
    if (
        pin_end + 1 < len(mem._turns)
        and getattr(mem._turns[pin_end], "tag", "") == "compaction_summary_user"
        and getattr(mem._turns[pin_end + 1], "tag", "") == "compaction_summary_assistant"
    ):
        prev_summary_pair = list(mem._turns[pin_end : pin_end + 2])
        prev_summary_tokens = int(mem._turn_tokens(prev_summary_pair[0])) + int(mem._turn_tokens(prev_summary_pair[1]))
        total -= prev_summary_tokens
        del mem._turns[pin_end : pin_end + 2]

    summary_reserve = 0
    if getattr(mem.cfg, "compact_evicted_summary", True):
        max_sum_chars = max(
            400,
            int(getattr(mem.cfg, "max_summary_chars", DEFAULT_MAX_SUMMARY_CHARS) or DEFAULT_MAX_SUMMARY_CHARS),
        )
        est_sum_tok = prev_summary_tokens if prev_summary_tokens > 0 else min(max_sum_chars // 4, 1300)
        summary_reserve = min(est_sum_tok, int(target_limit * 0.35))
    if force_target_tokens is not None:
        eff_target_limit = max(sys_tokens + 32, int(force_target_tokens))
    else:
        eff_target_limit = max(sys_tokens + 256, target_limit - summary_reserve)

    evicted_objs: list[Any] = []

    def _pop_next_at_pin() -> bool:
        nonlocal total
        if pin_end >= len(mem._turns) - keep_tail:
            return False
        t = mem._turns[pin_end]
        t_role = getattr(t, "role", "")
        if (
            pin_end + 2 <= len(mem._turns) - keep_tail
            and t_role == "user"
            and getattr(mem._turns[pin_end + 1], "role", "") == "assistant"
        ):
            pair = mem._turns[pin_end : pin_end + 2]
            total -= int(mem._turn_tokens(pair[0])) + int(mem._turn_tokens(pair[1]))
            del mem._turns[pin_end : pin_end + 2]
            evicted_objs.extend(pair)
            return True
        is_orphan_assistant = (
            t_role == "assistant"
            and (pin_end == 0 or getattr(mem._turns[pin_end - 1], "role", "") == "assistant")
        )
        is_duplicate_next_role = (
            pin_end + 1 < len(mem._turns) - keep_tail
            and getattr(mem._turns[pin_end + 1], "role", "") == t_role
        )
        if is_orphan_assistant or is_duplicate_next_role:
            # Defensive unjam: drop an orphaned/duplicate-role turn so strict user/assistant alternation recovers.
            total -= int(mem._turn_tokens(t))
            del mem._turns[pin_end : pin_end + 1]
            evicted_objs.append(t)
            return True
        return False

    while total > eff_target_limit:
        if not _pop_next_at_pin():
            break

    if not evicted_objs:
        if prev_summary_pair is not None:
            mem._turns[pin_end:pin_end] = prev_summary_pair
        if stage1_changed:
            mem._prefix_epoch += 1
            mem._needs_prefill = True
            if hasattr(mem, "_last_cached_tokens"):
                mem._last_cached_tokens = None
            return True
        return False

    if getattr(mem.cfg, "compact_evicted_summary", True):
        eff_chars = _effective_max_summary_chars(mem)
        prev_blocks = list(_ensure_fold_state(mem))
        prev_next_bid = int(getattr(mem, "_pf_next_block_id", 1))
        _append_evicted_turns_as_tier1_blocks(
            mem,
            evicted_objs,
            max_summary_chars=eff_chars,
        )

        summary_pair = _build_compaction_pair_bounded(mem)
        sum_tok = int(mem._turn_tokens(summary_pair[0])) + int(mem._turn_tokens(summary_pair[1]))
        if total + sum_tok > target_limit:
            popped_extra = False
            while total + sum_tok > target_limit and _pop_next_at_pin():
                popped_extra = True
            if popped_extra:
                mem._pf_fold_blocks = prev_blocks
                mem._pf_next_block_id = prev_next_bid
                _append_evicted_turns_as_tier1_blocks(
                    mem,
                    evicted_objs,
                    max_summary_chars=eff_chars,
                )
                summary_pair = _build_compaction_pair_bounded(mem)
        mem._turns[pin_end:pin_end] = summary_pair

    mem._evicted_turns += len(evicted_objs)
    mem._eviction_events += 1
    mem._prefix_epoch += 1
    mem._needs_prefill = True
    if hasattr(mem, "_last_cached_tokens"):
        mem._last_cached_tokens = None
    return True


def _is_realtime_llm(llm: Any) -> bool:
    if llm is None:
        return True
    try:
        if callable(getattr(llm, "_is_primary_realtime", None)) and llm._is_primary_realtime():
            return True
    except Exception:
        pass
    dialect = str(getattr(getattr(llm, "cfg", None), "dialect", "") or "").strip().lower()
    return dialect in ("openai_realtime", "gemini_live")


def _extract_valid_api_key(cfg: Any) -> str:
    if cfg is None or bool(getattr(cfg, "api_key_cleared", False)):
        return ""
    raw_key = ""
    api_key_fn = getattr(cfg, "api_key", None)
    if callable(api_key_fn):
        try:
            raw_key = str(api_key_fn() or "").strip()
        except Exception:
            raw_key = ""
    if not raw_key:
        raw_key = str(getattr(cfg, "api_key_value", "") or "").strip()
    return raw_key


def _resolve_slow_distill_target(reflector: Any) -> tuple[Any | None, str]:
    """Resolve `(slow_client, mode)` without touching fast slot or test stubs."""
    llm = getattr(reflector, "llm", None)
    if llm is None or _is_realtime_llm(llm):
        return None, ""
    slow_client = llm.active_slow_client() if callable(getattr(llm, "active_slow_client", None)) else llm
    if slow_client is None or _is_realtime_llm(slow_client):
        return None, ""

    # Path A: explicit bypass hook for unit-test stubs or custom clients.
    if callable(getattr(slow_client, "distill_fold_block", None)):
        return slow_client, "hook"

    # Path B: real HTTP client bypass (never mutates last_usage / last_ttft_ms / reflect_calls).
    if httpx is None:
        return None, ""
    http_client = getattr(slow_client, "_client", None)
    if not isinstance(http_client, httpx.AsyncClient) or getattr(http_client, "is_closed", False):
        return None, ""
    cfg = getattr(slow_client, "cfg", None)
    if cfg is None:
        return None, ""
    if bool(getattr(slow_client, "dry_run", False)) or bool(getattr(cfg, "dry_run", False)):
        return None, ""
    model = str(getattr(cfg, "model", "") or "").strip()
    base_url = str(getattr(cfg, "base_url", "") or "").strip()
    if model.lower() in ("", "your-vision-model") or not base_url:
        return None, ""
    raw_key = _extract_valid_api_key(cfg)
    if not raw_key and not is_local_or_lan_url(base_url):
        return None, ""
    return slow_client, "http"


def _parse_distilled_summary(raw_result: Any) -> str:
    """Extract clean summary text from `{"summary": "..."}` response object, LLMCallResult, or JSON string."""
    if raw_result is None:
        return ""
    obj: dict[str, Any] | None = None
    if isinstance(raw_result, dict):
        obj = raw_result
    else:
        raw_text = str(getattr(raw_result, "content", raw_result) or "").strip()
        if not raw_text:
            return ""
        cand = _THINK_BLOCK_RE.sub("", raw_text).strip()
        if "<think>" in cand.lower() and "</think>" not in cand.lower():
            last_brace = cand.rfind("{")
            if last_brace < 0:
                return ""
            cand = cand[last_brace:].strip()
        if cand.startswith("```"):
            cand = re.sub(r"^```(?:json)?\s*|\s*```$", "", cand, flags=re.IGNORECASE).strip()
        try:
            parsed = json.loads(cand)
            if isinstance(parsed, dict):
                obj = parsed
        except Exception:
            decoder = json.JSONDecoder()
            pos = cand.find("{")
            while pos >= 0:
                try:
                    parsed, _ = decoder.raw_decode(cand, pos)
                    if isinstance(parsed, dict):
                        obj = parsed
                        break
                except Exception:
                    pos = cand.find("{", pos + 1)
    if not isinstance(obj, dict):
        return ""
    val = obj.get("summary")
    if not isinstance(val, str):
        return ""
    cleaned = re.sub(r"\s+", " ", val).strip()
    if len(cleaned) > MAX_DISTILLED_SUMMARY_CHARS:
        cleaned = cleaned[: MAX_DISTILLED_SUMMARY_CHARS - 3].rstrip() + "..."
    return cleaned


def _build_fold_distill_messages(block: FoldBlock, *, goal: str) -> list[dict[str, Any]]:
    source_items = block.raw_snippets if block.raw_snippets else ([block.summary] if block.summary else [])
    timeline_text = "\n".join(source_items)[:6000]
    span_info = f"{block.ts_start}..{block.ts_end}"
    if block.seq_start is not None and block.seq_end is not None:
        span_info += f" | recall_history seq {block.seq_start}-{block.seq_end}"
    user_content = (
        f"Overall goal: {(goal or '(unknown)').strip()[:400]}\n"
        f"Fold Block #{block.block_id} (Tier-{block.tier}, {block.turn_count} turns, {span_info}):\n"
        f"{timeline_text}\n"
        "Compress with KEEP/DROP rules into {\"summary\": \"...\"}."
    )
    return [
        {"role": "system", "content": _FOLD_DISTILL_SYSTEM_PROMPT},
        {"role": "user", "content": user_content},
    ]


async def _call_slow_distill_hook(slow_client: Any, fold_messages: list[dict[str, Any]], *, goal: str) -> Any:
    fn = slow_client.distill_fold_block
    try:
        sig = inspect.signature(fn)
        accepts_goal = "goal" in sig.parameters or any(
            p.kind == inspect.Parameter.VAR_KEYWORD for p in sig.parameters.values()
        )
    except Exception:
        accepts_goal = True
    if accepts_goal:
        return await fn(fold_messages, goal=goal)
    return await fn(fold_messages)


async def _call_slow_distill_http(slow_client: Any, fold_messages: list[dict[str, Any]]) -> Any:
    cfg = slow_client.cfg
    raw_model = str(getattr(cfg, "model", "") or "")
    raw_base_url = str(getattr(cfg, "base_url", "") or "")
    raw_dialect = str(getattr(cfg, "dialect", "") or "deepseek")
    proto = str(getattr(cfg, "pf_protocol", "") or raw_dialect)
    tf = str(getattr(cfg, "pf_thinking_format", "auto") or "auto")
    spec = infer_model_thinking_spec(
        raw_model,
        raw_base_url,
        protocol=proto,
        thinking_format=tf,
        raw_dialect_hint=raw_dialect,
    )
    endpoint = resolve_wire_endpoint(raw_base_url, spec.protocol)
    raw_key = _extract_valid_api_key(cfg)

    base_headers: dict[str, str]
    headers_fn = getattr(slow_client, "_headers", None)
    if callable(headers_fn):
        try:
            base_headers = dict(headers_fn())
        except Exception:
            base_headers = {"Content-Type": "application/json"}
    else:
        base_headers = {"Content-Type": "application/json"}
        if raw_key:
            base_headers["Authorization"] = f"Bearer {raw_key}"

    # Isolate session header so sticky-session caches never evict the main conversation KV slot.
    sid = str(base_headers.get("X-SkyDive-Session-Id") or "default")
    base_headers["X-SkyDive-Session-Id"] = f"{sid}_fold"
    if "x-opencode-session" in base_headers:
        base_headers["x-opencode-session"] = f"{base_headers['x-opencode-session']}_fold"

    headers = build_wire_headers(base_headers, raw_key, spec.protocol)
    timeout_s = min(FOLD_DISTILL_TIMEOUT_CAP_S, max(0.5, float(getattr(cfg, "timeout_s", 15.0) or 15.0)))

    st_raw = getattr(slow_client, "_pf_adaptive_state", None)
    forced_min_effort = str(st_raw.get("forced_min_effort") or "") if isinstance(st_raw, dict) else ""
    stripped_params: set[str] = set(st_raw.get("stripped_params") or ()) if isinstance(st_raw, dict) else set()
    force_max_completion_tokens = bool(st_raw.get("force_max_completion_tokens", False)) if isinstance(st_raw, dict) else False
    http_client = slow_client._client

    resp = None
    for attempt in range(2):
        payload = build_slot_payload(
            model=raw_model,
            base_url=raw_base_url,
            messages=fold_messages,
            stream=False,
            base_max_tokens=FOLD_DISTILL_MAX_TOKENS,
            temperature=None,
            omit_temperature=True,
            json_mode=True,
            spec=spec,
            requested_effort="disabled",
            is_reflection=False,
            forced_min_effort=forced_min_effort,
            stripped_params=stripped_params,
            force_max_completion_tokens=force_max_completion_tokens,
        )
        resp = await http_client.post(endpoint, headers=headers, json=payload, timeout=timeout_s)
        if resp.status_code < 400:
            break
        if resp.status_code >= 500 or attempt >= 1:
            return None
        err_text = (resp.text or "")[:360]
        rec = classify_recoverable_400(resp.status_code, err_text, payload)
        if rec is None:
            return None
        action, detail = rec
        if action == "force_min_thinking" and forced_min_effort != detail:
            forced_min_effort = detail
            continue
        if action == "use_max_completion_tokens" and not force_max_completion_tokens:
            force_max_completion_tokens = True
            continue
        if action == "strip_param" and detail not in stripped_params:
            stripped_params.add(detail)
            continue
        return None

    if resp is None or resp.status_code >= 400:
        return None
    try:
        data = resp.json()
    except Exception:
        return None
    if not isinstance(data, dict):
        return None
    content, reasoning, _ = parse_non_stream_response(data, spec.protocol)
    if not content and reasoning:
        if _parse_distilled_summary(reasoning):
            return reasoning
    return content


def _is_block_eligible_for_distill(block: FoldBlock) -> bool:
    if block.distilled or block.distill_attempts >= MAX_BLOCK_DISTILL_ATTEMPTS:
        return False
    return (
        block.tier >= 2
        or block.turn_count >= 4
        or len(block.raw_snippets) >= 4
        or len(block.summary) >= 240
    )


def _get_mem_distill_lock(mem: Any) -> asyncio.Lock:
    lock = getattr(mem, "_pf_distill_lock", None)
    if not isinstance(lock, asyncio.Lock):
        lock = asyncio.Lock()
        setattr(mem, "_pf_distill_lock", lock)
    return lock


def _prefold_old_text_pairs_if_high(mem: Any, *, estimate_tokens_fn: Any) -> bool:
    """Incremental gated pre-fold at high watermark when >= 12 de-imaged text pairs exist."""
    sys_tok = int(estimate_tokens_fn(mem.system_prompt))
    total = sys_tok + sum(int(mem._turn_tokens(t)) for t in mem._turns)
    high_r = float(getattr(mem.cfg, "evict_high_ratio", 0.90) or 0.90)
    idle_r = float(getattr(mem.cfg, "rollover_idle_ratio", 0.85) or 0.85)
    eff_prefold_r = max(PREFOLD_HIGH_RATIO, min(high_r, idle_r) - 0.05)
    if total < int(eff_prefold_r * mem.input_budget):
        return False

    pin_end = _safe_aligned_pin_end(mem)
    has_summary = (
        pin_end + 1 < len(mem._turns)
        and getattr(mem._turns[pin_end], "tag", "") == "compaction_summary_user"
        and getattr(mem._turns[pin_end + 1], "tag", "") == "compaction_summary_assistant"
    )
    scan_start = pin_end + 2 if has_summary else pin_end
    recent_cut_idx = min(_compute_recent_visual_cut_idx(mem, pin_end=scan_start), max(scan_start, len(mem._turns) - 2))

    pair_count = 0
    cursor = scan_start
    while cursor + 1 < recent_cut_idx:
        t_u = mem._turns[cursor]
        t_a = mem._turns[cursor + 1]
        if getattr(t_u, "role", "") != "user" or getattr(t_a, "role", "") != "assistant":
            break
        u_frames = t_u.all_frames() if hasattr(t_u, "all_frames") else ([t_u.frame] if getattr(t_u, "frame", None) is not None else [])
        a_frames = t_a.all_frames() if hasattr(t_a, "all_frames") else ([t_a.frame] if getattr(t_a, "frame", None) is not None else [])
        if u_frames or a_frames:
            break
        pair_count += 1
        cursor += 2

    if pair_count < PREFOLD_MIN_TEXT_PAIRS:
        return False

    fold_pairs = min(pair_count, max(8, pair_count // 2))
    slice_turns = fold_pairs * 2
    evicted_slice = list(mem._turns[scan_start : scan_start + slice_turns])
    del mem._turns[scan_start : scan_start + slice_turns]

    _append_evicted_turns_as_tier1_blocks(
        mem,
        evicted_slice,
        max_summary_chars=_effective_max_summary_chars(mem),
    )
    mem._evicted_turns += len(evicted_slice)
    mem._eviction_events += 1

    # Atomically insert/update deterministic summary_pair at the locked pre-deletion pin_end
    # so subsequent async distillation cancellation cannot leave torn state or invert chronology.
    summary_pair = _build_compaction_pair_bounded(mem)
    if has_summary:
        mem._turns[pin_end : pin_end + 2] = summary_pair
    else:
        mem._turns[pin_end:pin_end] = summary_pair
    _sync_archived_lines_from_blocks(mem)
    mem._prefix_epoch += 1
    mem._needs_prefill = True
    if hasattr(mem, "_last_cached_tokens"):
        mem._last_cached_tokens = None
    return True


def _refresh_memory_compaction_pair(mem: Any, *, increment_epoch: bool = True) -> None:
    summary_pair = _build_compaction_pair_bounded(mem)
    existing_idx = -1
    for i in range(len(mem._turns) - 1):
        if (
            getattr(mem._turns[i], "tag", "") == "compaction_summary_user"
            and getattr(mem._turns[i + 1], "tag", "") == "compaction_summary_assistant"
        ):
            existing_idx = i
            break
    if existing_idx >= 0:
        mem._turns[existing_idx : existing_idx + 2] = summary_pair
    else:
        pin_end = _safe_aligned_pin_end(mem)
        mem._turns[pin_end:pin_end] = summary_pair
    if increment_epoch:
        mem._prefix_epoch += 1
    mem._needs_prefill = True
    if hasattr(mem, "_last_cached_tokens"):
        mem._last_cached_tokens = None


async def _maybe_distill_memory_after_reflect(
    reflector: Any,
    *,
    memory: Any,
    goal: str,
    estimate_tokens_fn: Any,
) -> bool:
    """Async Slow-Brain bypass KEEP/DROP distillation with zero fast-loop blocking & full fault isolation."""
    if memory is None or not _has_required_memory_attrs(memory):
        return False
    if not getattr(memory.cfg, "compact_evicted_summary", True):
        return False

    slow_client, mode = _resolve_slow_distill_target(reflector)
    if slow_client is None or not mode:
        return False

    async with _get_mem_distill_lock(memory):
        clear_epoch = int(getattr(memory, "_pf_clear_epoch", 0))
        blocks = _ensure_fold_state(memory)
        eff_max_chars = _effective_max_summary_chars(memory)
        prefolded = _prefold_old_text_pairs_if_high(memory, estimate_tokens_fn=estimate_tokens_fn)

        if not blocks:
            return prefolded

        post_mutated = False
        try:
            # 2. Check pagoda promotion threshold before distillation so Tier-2 can be refined in a single call.
            t1_count = sum(1 for b in blocks if b.tier == 1)
            blocks_budget = max(200, eff_max_chars - len(SUMMARY_HEADER) - 1)
            if t1_count >= TIER1_ASYNC_PROMOTION_THRESHOLD or _rendered_blocks_len(blocks) > blocks_budget:
                if _promote_fold_blocks_pagoda(
                    memory,
                    max_summary_chars=eff_max_chars,
                    tier1_threshold=TIER1_ASYNC_PROMOTION_THRESHOLD,
                ):
                    post_mutated = True

            # 3. Distill oldest eligible undistilled FoldBlock(s) via isolated Slow-Brain bypass.
            candidates = [b for b in blocks if _is_block_eligible_for_distill(b)][:MAX_DISTILL_BLOCKS_PER_REFLECT]
            for blk in candidates:
                orig_tier = blk.tier
                orig_turns = blk.turn_count
                blk.distill_attempts += 1
                fold_messages = _build_fold_distill_messages(blk, goal=goal)
                try:
                    if mode == "hook":
                        raw_out = await _call_slow_distill_hook(slow_client, fold_messages, goal=goal)
                    else:
                        raw_out = await _call_slow_distill_http(slow_client, fold_messages)
                except asyncio.CancelledError:
                    raise
                except Exception as exc:
                    print(
                        f"[MemoryCompaction] WARNING: slow-brain fold distillation fallback (block #{blk.block_id}): {exc}",
                        file=sys.stderr,
                        flush=True,
                    )
                    continue

                if int(getattr(memory, "_pf_clear_epoch", 0)) != clear_epoch or getattr(memory, "_pf_fold_blocks", None) is not blocks:
                    return False
                if not any(b is blk for b in blocks) or blk.tier != orig_tier or blk.turn_count != orig_turns:
                    continue

                distilled_text = _parse_distilled_summary(raw_out)
                if distilled_text:
                    blk.summary = distilled_text
                    blk.distilled = True
                    post_mutated = True
        finally:
            if (
                post_mutated
                and int(getattr(memory, "_pf_clear_epoch", 0)) == clear_epoch
                and getattr(memory, "_pf_fold_blocks", None) is blocks
                and blocks
            ):
                _sync_archived_lines_from_blocks(memory)
                _refresh_memory_compaction_pair(memory, increment_epoch=(not prefolded))
        return prefolded or post_mutated


def _upgrade_legacy_summary_budget(cfg_ctx: Any) -> None:
    if cfg_ctx is not None and hasattr(cfg_ctx, "max_summary_chars"):
        if hasattr(cfg_ctx, "_pf_explicit_max_summary_chars"):
            return
        if getattr(cfg_ctx, "max_summary_chars", None) == LEGACY_UPSTREAM_MAX_SUMMARY_CHARS:
            cfg_ctx.max_summary_chars = DEFAULT_MAX_SUMMARY_CHARS
        setattr(cfg_ctx, "_pf_explicit_max_summary_chars", False)


class MemoryCompactionPlugin(BridgePlugin):
    """Non-intrusive two-stage pagoda FoldBlock compaction + Slow-Brain async KEEP/DROP distillation."""

    name = "memory_compaction"

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.agent.reflector as reflector_mod
        import skydive_agent.config as config_mod
        import skydive_agent.context.memory as memory_mod

        # 1. Upgrade ContextConfig.max_summary_chars default from 3200 (~800 tok) to 4800 (~1,200 tok)
        #    while preserving any explicit caller override.
        ctx_cfg_cls = getattr(config_mod, "ContextConfig", None)
        if ctx_cfg_cls is not None and hasattr(ctx_cfg_cls, "__init__"):
            if hasattr(ctx_cfg_cls, "__dataclass_fields__") and "max_summary_chars" in ctx_cfg_cls.__dataclass_fields__:
                ctx_cfg_cls.__dataclass_fields__["max_summary_chars"].default = DEFAULT_MAX_SUMMARY_CHARS
            if getattr(ctx_cfg_cls, "max_summary_chars", None) == LEGACY_UPSTREAM_MAX_SUMMARY_CHARS:
                setattr(ctx_cfg_cls, "max_summary_chars", DEFAULT_MAX_SUMMARY_CHARS)

            orig_cfg_init = ctx_cfg_cls.__init__
            if not getattr(orig_cfg_init, "_pf_compaction_wrapped", False):
                try:
                    cfg_sig = inspect.signature(orig_cfg_init)
                    has_max_summary_param = "max_summary_chars" in cfg_sig.parameters
                except Exception:
                    cfg_sig = None
                    has_max_summary_param = False

                def _patched_ctx_cfg_init(self_cfg: Any, *args: Any, **kwargs: Any) -> None:
                    explicit = "max_summary_chars" in kwargs
                    if not explicit and cfg_sig is not None and has_max_summary_param and args:
                        try:
                            bound = cfg_sig.bind_partial(self_cfg, *args, **kwargs)
                            explicit = "max_summary_chars" in bound.arguments
                        except Exception:
                            explicit = False
                    orig_cfg_init(self_cfg, *args, **kwargs)
                    try:
                        setattr(self_cfg, "_pf_explicit_max_summary_chars", bool(explicit))
                        if not explicit and getattr(self_cfg, "max_summary_chars", None) == LEGACY_UPSTREAM_MAX_SUMMARY_CHARS:
                            self_cfg.max_summary_chars = DEFAULT_MAX_SUMMARY_CHARS
                    except Exception:
                        pass

                setattr(_patched_ctx_cfg_init, "_pf_compaction_wrapped", True)
                ctx_cfg_cls.__init__ = _patched_ctx_cfg_init

        # 2. Replace `_compact_turn_snippet` with high-SNR template-free extractor (with fallback protection).
        orig_snippet = getattr(memory_mod, "_compact_turn_snippet", None)
        if callable(orig_snippet) and not getattr(orig_snippet, "_pf_compaction_wrapped", False):
            def _patched_compact_turn_snippet(turn: Any) -> str:
                try:
                    return compact_turn_snippet_high_snr(turn)
                except Exception as exc:
                    print(
                        f"[MemoryCompaction] WARNING: snippet compaction fallback: {exc}",
                        file=sys.stderr,
                        flush=True,
                    )
                    return orig_snippet(turn)

            setattr(_patched_compact_turn_snippet, "_pf_compaction_wrapped", True)
            memory_mod._compact_turn_snippet = _patched_compact_turn_snippet

        # 3. Wrap `SharedKVCacheMemory32K` state lifecycle, compaction pair rendering, and watermark handlers.
        mem_cls = getattr(memory_mod, "SharedKVCacheMemory32K", None)
        estimate_fn = getattr(memory_mod, "estimate_text_tokens", None)
        turn_cls = getattr(memory_mod, "MemoryTurn", None)
        if mem_cls is not None and callable(estimate_fn):
            orig_mem_init = getattr(mem_cls, "__init__", None)
            if callable(orig_mem_init) and not getattr(orig_mem_init, "_pf_compaction_wrapped", False):
                def _patched_mem_init(self_mem: Any, *args: Any, **kwargs: Any) -> None:
                    orig_mem_init(self_mem, *args, **kwargs)
                    try:
                        _upgrade_legacy_summary_budget(getattr(self_mem, "cfg", None))
                        self_mem._pf_fold_blocks = []
                        self_mem._pf_next_block_id = 1
                        self_mem._pf_clear_epoch = 0
                    except Exception:
                        pass

                setattr(_patched_mem_init, "_pf_compaction_wrapped", True)
                mem_cls.__init__ = _patched_mem_init

            orig_clear = getattr(mem_cls, "clear", None)
            if callable(orig_clear) and not getattr(orig_clear, "_pf_compaction_wrapped", False):
                def _patched_clear(self_mem: Any) -> None:
                    orig_clear(self_mem)
                    try:
                        self_mem._pf_fold_blocks = []
                        self_mem._pf_next_block_id = 1
                        self_mem._pf_clear_epoch = int(getattr(self_mem, "_pf_clear_epoch", 0)) + 1
                        bg_task = getattr(self_mem, "_pf_bg_distill_task", None)
                        if isinstance(bg_task, asyncio.Task) and not bg_task.done() and bg_task is not asyncio.current_task():
                            setattr(bg_task, "_pf_cancelled_by_clear", True)
                            bg_task.cancel()
                        self_mem._pf_bg_distill_task = None
                    except Exception:
                        pass

                setattr(_patched_clear, "_pf_compaction_wrapped", True)
                mem_cls.clear = _patched_clear

            orig_build_pair = getattr(mem_cls, "_build_compaction_pair", None)
            if callable(orig_build_pair) and not getattr(orig_build_pair, "_pf_compaction_wrapped", False):
                def _patched_build_compaction_pair(self_mem: Any) -> list[Any]:
                    blocks = getattr(self_mem, "_pf_fold_blocks", None)
                    if isinstance(blocks, list) and blocks and turn_cls is not None:
                        try:
                            max_chars = _effective_max_summary_chars(self_mem)
                            summary_text = _render_compaction_summary_text(self_mem, max_summary_chars=max_chars)
                            now = time.time()
                            return [
                                turn_cls(role="user", text=summary_text, frame=None, ts=now, tag="compaction_summary_user"),
                                turn_cls(
                                    role="assistant",
                                    text="Acknowledged archived summary. Continuing with full awareness of earlier context and history.txt.",
                                    frame=None,
                                    ts=now,
                                    tag="compaction_summary_assistant",
                                ),
                            ]
                        except Exception as exc:
                            print(
                                f"[MemoryCompaction] WARNING: FoldBlock summary fallback: {exc}",
                                file=sys.stderr,
                                flush=True,
                            )
                    return orig_build_pair(self_mem)

                setattr(_patched_build_compaction_pair, "_pf_compaction_wrapped", True)
                mem_cls._build_compaction_pair = _patched_build_compaction_pair

            orig_maybe_evict = getattr(mem_cls, "_maybe_block_evict", None)
            if callable(orig_maybe_evict) and not getattr(orig_maybe_evict, "_pf_compaction_wrapped", False):
                def _patched_maybe_block_evict(self_mem: Any) -> bool:
                    if not _has_required_memory_attrs(self_mem):
                        return orig_maybe_evict(self_mem)
                    try:
                        _upgrade_legacy_summary_budget(getattr(self_mem, "cfg", None))
                        sys_tok = int(estimate_fn(self_mem.system_prompt))
                        total = sys_tok + sum(int(self_mem._turn_tokens(t)) for t in self_mem._turns)
                        high_ratio = float(getattr(self_mem.cfg, "evict_high_ratio", 0.90) or 0.90)
                        high_limit = int(self_mem.input_budget * high_ratio)
                        if total <= high_limit:
                            return False
                        return _run_two_stage_compaction(
                            self_mem,
                            estimate_tokens_fn=estimate_fn,
                            keep_tail=1,
                        )
                    except Exception as exc:
                        print(
                            f"[MemoryCompaction] WARNING: _maybe_block_evict fallback: {exc}",
                            file=sys.stderr,
                            flush=True,
                        )
                        return orig_maybe_evict(self_mem)

                setattr(_patched_maybe_block_evict, "_pf_compaction_wrapped", True)
                mem_cls._maybe_block_evict = _patched_maybe_block_evict

            orig_compact_target = getattr(mem_cls, "_compact_to_target", None)
            if callable(orig_compact_target) and not getattr(orig_compact_target, "_pf_compaction_wrapped", False):
                def _patched_compact_to_target(self_mem: Any, total: int) -> bool:
                    if not _has_required_memory_attrs(self_mem):
                        return orig_compact_target(self_mem, total)
                    try:
                        _upgrade_legacy_summary_budget(getattr(self_mem, "cfg", None))
                        return _run_two_stage_compaction(
                            self_mem,
                            estimate_tokens_fn=estimate_fn,
                            keep_tail=2,
                        )
                    except Exception as exc:
                        print(
                            f"[MemoryCompaction] WARNING: _compact_to_target fallback: {exc}",
                            file=sys.stderr,
                            flush=True,
                        )
                        return orig_compact_target(self_mem, total)

                setattr(_patched_compact_to_target, "_pf_compaction_wrapped", True)
                mem_cls._compact_to_target = _patched_compact_to_target

            orig_prune_images = getattr(mem_cls, "prune_old_images", None)
            if callable(orig_prune_images) and not getattr(orig_prune_images, "_pf_compaction_wrapped", False):
                def _patched_prune_old_images(
                    self_mem: Any,
                    *,
                    keep_recent_frames: int = 3,
                    force: bool = False,
                ) -> int:
                    if force or not _has_required_memory_attrs(self_mem):
                        return orig_prune_images(self_mem, keep_recent_frames=keep_recent_frames)
                    try:
                        _upgrade_legacy_summary_budget(getattr(self_mem, "cfg", None))
                        sys_tok = int(estimate_fn(self_mem.system_prompt))
                        total = sys_tok + sum(int(self_mem._turn_tokens(t)) for t in self_mem._turns)
                        high_ratio = float(getattr(self_mem.cfg, "evict_high_ratio", 0.90) or 0.90)
                        idle_ratio = float(getattr(self_mem.cfg, "rollover_idle_ratio", 0.85) or 0.85)
                        watermark = int(self_mem.input_budget * min(high_ratio, idle_ratio))
                        if total < watermark:
                            # Below sliding-window watermark: keep 100% append-only history & Prefix KV-Cache hit!
                            return 0
                        before_imgs = sum(
                            len(t.all_frames() if hasattr(t, "all_frames") else ([t.frame] if getattr(t, "frame", None) is not None else []))
                            for t in self_mem._turns
                        )
                        _run_two_stage_compaction(
                            self_mem,
                            estimate_tokens_fn=estimate_fn,
                            keep_tail=2,
                        )
                        after_imgs = sum(
                            len(t.all_frames() if hasattr(t, "all_frames") else ([t.frame] if getattr(t, "frame", None) is not None else []))
                            for t in self_mem._turns
                        )
                        return max(0, before_imgs - after_imgs)
                    except Exception as exc:
                        print(
                            f"[MemoryCompaction] WARNING: prune_old_images fallback: {exc}",
                            file=sys.stderr,
                            flush=True,
                        )
                        return orig_prune_images(self_mem, keep_recent_frames=keep_recent_frames)

                setattr(_patched_prune_old_images, "_pf_compaction_wrapped", True)
                mem_cls.prune_old_images = _patched_prune_old_images

        # 4. Non-intrusively wrap `PostActionReflector.evaluate` for Slow-Brain async bypass KEEP/DROP distillation.
        ref_cls = getattr(reflector_mod, "PostActionReflector", None)
        if ref_cls is not None and callable(estimate_fn):
            orig_reflect_eval = getattr(ref_cls, "evaluate", None)
            if callable(orig_reflect_eval) and not getattr(orig_reflect_eval, "_pf_compaction_wrapped", False):
                async def _patched_reflect_evaluate(self_ref: Any, *r_args: Any, **r_kwargs: Any) -> Any:
                    report = await orig_reflect_eval(self_ref, *r_args, **r_kwargs)
                    distill_task: asyncio.Task[Any] | None = None
                    try:
                        mem_obj = r_kwargs.get("memory")
                        if mem_obj is None:
                            for arg in r_args:
                                if _has_required_memory_attrs(arg):
                                    mem_obj = arg
                                    break
                        goal_str = str(r_kwargs.get("goal") or "")
                        if mem_obj is not None:
                            distill_task = asyncio.create_task(
                                _maybe_distill_memory_after_reflect(
                                    self_ref,
                                    memory=mem_obj,
                                    goal=goal_str,
                                    estimate_tokens_fn=estimate_fn,
                                )
                            )

                            def _log_distill_exc(t: asyncio.Task[Any]) -> None:
                                if t.cancelled():
                                    return
                                exc_t = t.exception()
                                if exc_t is not None:
                                    print(
                                        f"[MemoryCompaction] WARNING: background distillation error: {exc_t}",
                                        file=sys.stderr,
                                        flush=True,
                                    )

                            distill_task.add_done_callback(_log_distill_exc)
                            setattr(mem_obj, "_pf_bg_distill_task", distill_task)
                            try:
                                await asyncio.wait_for(asyncio.shield(distill_task), timeout=FOLD_DISTILL_GRACE_WAIT_S)
                            except asyncio.TimeoutError:
                                pass
                    except asyncio.CancelledError:
                        cur_t = asyncio.current_task()
                        if (
                            distill_task is not None
                            and getattr(distill_task, "_pf_cancelled_by_clear", False)
                            and (cur_t is None or cur_t.cancelling() == 0)
                        ):
                            pass
                        else:
                            raise
                    except Exception as exc:
                        print(
                            f"[MemoryCompaction] WARNING: post-reflect distillation skipped: {exc}",
                            file=sys.stderr,
                            flush=True,
                        )
                    return report

                setattr(_patched_reflect_evaluate, "_pf_compaction_wrapped", True)
                ref_cls.evaluate = _patched_reflect_evaluate

    def on_bridge_session_ready(self, bridge: Any, session: Any) -> None:
        for owner in (getattr(bridge, "app", None), session):
            if owner is None:
                continue
            rt = getattr(getattr(owner, "state", None), "runtime", None) or getattr(owner, "runtime", None)
            if rt is not None:
                cfg_ctx = getattr(getattr(rt, "cfg", None), "context", None)
                _upgrade_legacy_summary_budget(cfg_ctx)
                mem_ctx = getattr(getattr(rt, "memory", None), "cfg", None)
                _upgrade_legacy_summary_budget(mem_ctx)
