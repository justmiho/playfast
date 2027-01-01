"""Plugin: Self-Evolving Persistent Desktop Playbook (`PlaybookPlugin`).

Strictly OS-agnostic (`docs/miniskydive-upstream-sync.md` §一.2): persists host-side
procedural memory in `<playfast_data_dir>/agent_playbook.json` via `HostOSBackend`
with zero modifications to `third_party/miniskydive`.

Design pillars:
  1. **Thousand-Entry Two-Level Storage (`scope` + `tags`)**:
     Supports up to 1,500 entries partitioned by `global` or `app:<process_name>` plus
     sub-scenario `tags` (website/window title keywords, bilingual aliases, task intents)
     so different websites inside `msedge.exe`/`chrome.exe` or games inside `wegame.exe`
     coexist independently without overwriting one another.
  2. **Zero-Intrusion Main Reflector + Post-Task Async Text-Only Distiller**:
     - NEVER mutates `Message 0 (System Prompt)` or `PostActionReflector`'s 3-key JSON
       schema/instructions (`[Playbook Hints]` Delta notes are appended only to user
       context turns, preserving 100% KV-cache prefix reuse).
     - Smooth one-shot tasks (or 1-2 transient no-effect clicks that self-recover) do ZERO
       extra LLM calls and NEVER auto-write.
     - Post-task isolated lightweight JSON distillation runs strictly in the background
       (zero screenshots, isolated `session_id`, `reasoning_effort="disabled"`) ONLY when:
       (a) Explicit user remember request (classified to skip transient utterances and
           avoid blindly binding the foreground process);
       (b) Task succeeded after real friction: 3-strike / loop guard, action error,
           multi-round slow-brain replanning (`reflect_rounds >= 2` with replan), or
           `run_bash` / `recall_history` tool recovery.
     - Supports explicit `replace_id` (in-place update) and `invalidate_ids` (targeted
       eviction of outdated `auto` entries) while rejecting raw pixel coordinates.
  3. **Sub-Millisecond Top-K BM25 Retrieval & KV-Cache-Safe Delta Tail Injection**:
     - Injects at most Top 4 relevant entries (`<= 420` chars) at the tail of the user turn,
       once per entry per memory window (Delta-only, 100% `ephemeral -> commit` identical).
     - Global quota protection (`MAX_GLOBAL_PER_TURN = 2`) reserves slots for active `app:`
       entries whenever app-specific candidates exist.
  4. **Four-Tier Staleness Metabolism & User-Safe Idle Consolidation**:
     - 1ms pre-injection filesystem check deletes ONLY `auto` entries whose unambiguous
       local path vanished (space-aware path extraction; `user` entries never auto-deleted);
     - Targeted empirical falsification (no collective punishment on successful tasks; on
       failure, penalize only `auto` entries in `active_scopes`, evicting at `fail_streak >= 2`);
     - 90-day lazy TTL for cold `auto` entries (`user` entries never expire);
     - Debounced post-task idle background text-only consolidation (`>= 3` overlapping `auto`
       entries only; `user` entries passed strictly as read-only references, never mutated).
"""
from __future__ import annotations

import asyncio
import contextvars
from dataclasses import asdict, dataclass, field
import hashlib
import json
import math
import os
from pathlib import Path
import re
import sys
import tempfile
import time
import weakref
from typing import Any

from os_backend import DesktopStateSnapshot, HostOSBackend, get_host_os_backend

from . import BridgePlugin, PluginManager, get_enrich_memory_context
from .dual_brain import invoke_isolated_json_llm

MAX_PLAYBOOK_ENTRIES = 1500
AUTO_TTL_SECONDS = 90.0 * 86400.0
MAX_INJECTED_PER_TURN = 4
MAX_INJECTED_CHARS = 420
MAX_GLOBAL_PER_TURN = 2
CONSOLIDATE_IDLE_DEBOUNCE_SECONDS = 6.0

# Reject rules containing fragile raw pixel coordinate instructions (e.g. `(540, 320)`, `click 540 320`, `x=540`).
_COORD_PAIR_RE = re.compile(
    r"(?:\b(?:click|double_click|right_click|move|drag|mouse_down|zoom)\s+\d{2,4}\s+\d{2,4}\b)"
    r"|(?:\(\s*\d{2,4}\s*[,，]\s*\d{2,4}\s*\))"
    r"|(?:\b[xy]\s*[:=]\s*\d{2,4}\b)"
    r"|(?:\b\d{3,4}\s*[,，]\s*\d{3,4}\b)",
    re.IGNORECASE,
)

# Extract explicit local filesystem paths (space-aware quoted & extension-terminated paths).
_QUOTED_PATH_RE = re.compile(
    r"""(?P<q>["'`])(?P<p>(?:[A-Za-z]:[\\/]|~|/(?:home|usr|opt|etc|var|Applications|Users)/)[^"'`\r\n<>*?|]+)(?P=q)"""
)
_WIN_EXT_PATH_RE = re.compile(
    r"""[A-Za-z]:[\\/][^\r\n:"'<>|*?，。；！）)\]]+?\.[A-Za-z][A-Za-z0-9]{0,7}(?=$|[\s"'<>|*?，。；！）)\],;\u4e00-\u9fff])"""
)
_WIN_PATH_RE = re.compile(r"[A-Za-z]:[\\/][^\s\"'<>|*?，。；！）)\]]+")
_WIN_TRUNCATED_SPACE_LOOKAHEAD_RE = re.compile(r"^\s+[A-Za-z0-9_().\-]+[\\/]")
_POSIX_PATH_RE = re.compile(r"(?:~|/(?:home|usr|opt|etc|var|Applications|Users))/[^\s\"'<>|*，。；！）)\]]+")

# Explicit user memory / forget voice & text directives.
_USER_REMEMBER_RE = re.compile(
    r"^\s*(?:请\s*)?(?:帮我\s*)?(?:记住|记一下|记下来|添加经验|写入经验|remember)\s*(?:[：:，,\s]|以后)?\s*(.+)$",
    re.IGNORECASE | re.DOTALL,
)
_COMPOUND_USER_REMEMBER_RE = re.compile(
    r"(?:^|[，,。；;！!\n])\s*(?:请\s*)?(?:帮我\s*)?(?:记住|记一下|记下来|添加经验|写入经验|remember\s+(?:that|to)\b)",
    re.IGNORECASE,
)
# Detect compound commands like "记住……，现在帮我打开……" that must NOT short-circuit.
_COMPOUND_ACTION_TAIL_RE = re.compile(
    r"(?:[，,。;；]\s*(?:现在|马上|立刻|顺便|麻烦|请(?:帮我)?|帮我|去(?:帮我)?|赶紧|and\s+(?:now|please|open|click|run|start|launch|search|help)|now\s+(?:please\s+)?(?:open|click|run|start|launch|search|help|do|go)))"
    r"|(?:(?:并且|并|然后|接着)\s*(?:现在|马上|立刻|帮我|请帮我))",
    re.IGNORECASE,
)
# Detect transient in-session reminders (e.g. "记住这个报错信息，一会发给张三") that must NOT be saved as persistent habits.
_TRANSIENT_REMEMBER_RE = re.compile(
    r"(?:记住|记一下|记下来|remember)\s*(?:[：:，,\s]*)"
    r"(?:这个|当前|这段|这条|上面|屏幕(?:上)?(?:的)?|刚才(?:的)?|这里的|this|that|current)\s*"
    r"(?:报错|错误(?:信息)?|日志|密码|验证码|口令|密钥|数字|号码|编号|订单号|单号|地址|链接|内容|截图|画面|数值|结果|error|code|token|text|message)"
    r"|(?:一会|待会|待会儿|稍后|等下|等会|回头)\s*(?:帮我\s*)?(?:发给|告诉|粘贴|填入|复制|回复|提醒|发送)",
    re.IGNORECASE,
)
_USER_FORGET_RE = re.compile(
    r"^\s*(?:请\s*)?(?:帮我\s*)?(?:删除|清除|移除)\s*(?:关于\s*)?(.+?)\s*(?:的)?(?:经验手册|经验|playbook)\s*[。！!？?]*\s*$"
    r"|^\s*(?:请\s*)?(?:帮我\s*)?(?:忘掉|忘记)\s*(?:关于\s*)?(.+?)\s*(?:的)?(?:经验手册|经验|偏好|习惯|playbook)\s*[。！!？?]*\s*$"
    r"|^\s*(?:请\s*)?(?:帮我\s*)?(?:忘掉|忘记)\s*(?:这条|刚才(?:记)?的|之前(?:记)?的|关于\s*.+?\s*的)\s*(?:记忆|规则)\s*[。！!？?]*\s*$"
    r"|^\s*(?:forget|delete|remove)\s+playbook\s+(.+)$",
    re.IGNORECASE,
)
_PB_HINT_ID_RE = re.compile(r"\[#(pb_[0-9a-fA-F]+)\b")
_FALLBACK_BG_TASKS: set[asyncio.Task[Any]] = set()

_TOKEN_RE = re.compile(r"[a-z0-9_.\-]+|[\u4e00-\u9fff]+", re.IGNORECASE)
_GENERIC_TITLE_TOKENS = frozenset({
    "主页", "首页", "桌面", "microsoft", "edge", "chrome", "browser", "window",
    "窗口", "页面", "new", "tab", "标签", "标签页", "无标题", "untitled",
})


def _extract_json_dict_with_key(raw: str, key: str) -> dict[str, Any] | None:
    """Safely scan `raw` using `JSONDecoder.raw_decode` to locate a JSON object containing `key`."""
    if not raw or key not in raw:
        return None
    decoder = json.JSONDecoder()
    idx = 0
    n = len(raw)
    while idx < n:
        brace = raw.find("{", idx)
        if brace < 0:
            break
        try:
            obj, end = decoder.raw_decode(raw, brace)
        except Exception:
            idx = brace + 1
            continue
        if isinstance(obj, dict) and key in obj:
            return obj
        idx = max(brace + 1, end)
    return None


def contains_pixel_coordinates(rule: str) -> bool:
    return bool(_COORD_PAIR_RE.search(rule or ""))


def _mask_span(buf: list[str], start: int, end: int) -> None:
    for i in range(start, end):
        buf[i] = " "


def extract_referenced_paths(text: str) -> list[str]:
    """Extract unambiguous local filesystem paths, preserving spaces inside quoted/extension paths."""
    if not text:
        return []
    found: list[str] = []
    remaining_chars = list(text)

    # 1. Quoted/backticked full paths (handles spaces cleanly).
    for m in _QUOTED_PATH_RE.finditer(text):
        p = m.group("p").strip().rstrip(".,;:")
        if len(p) >= 4 and p not in found:
            found.append(p)
        _mask_span(remaining_chars, m.start(), m.end())

    remaining = "".join(remaining_chars)

    # 2. Unquoted Windows paths ending with an explicit file extension (allows spaces in parent dirs).
    win_ext_chars = list(remaining)
    for m in _WIN_EXT_PATH_RE.finditer(remaining):
        p = m.group(0).strip().rstrip(".,;:")
        if len(p) >= 4 and p not in found:
            found.append(p)
        _mask_span(win_ext_chars, m.start(), m.end())

    remaining = "".join(win_ext_chars)

    # 3. Remaining non-whitespace Windows / POSIX paths; skip Windows matches truncated at a space segment.
    for m in _WIN_PATH_RE.finditer(remaining):
        if _WIN_TRUNCATED_SPACE_LOOKAHEAD_RE.match(remaining[m.end() :]):
            continue
        p = m.group(0).rstrip(".,;:")
        if len(p) >= 4 and p not in found:
            found.append(p)

    for m in _POSIX_PATH_RE.finditer(remaining):
        p = m.group(0).rstrip(".,;:")
        if len(p) >= 4 and p not in found:
            found.append(p)

    return found


def normalize_scope(raw_scope: str | None) -> str:
    s = (raw_scope or "").strip().lower()
    if not s or s == "global":
        return "global"
    if s.startswith("app:"):
        app = s[4:].strip()
        return f"app:{app}" if app else "global"
    return f"app:{s}"


def scope_display_label(scope: str) -> str:
    s = normalize_scope(scope)
    return "全局" if s == "global" else s[4:]


def _tokenize_for_bm25(text: str) -> list[str]:
    """Stdlib hybrid tokenizer: ASCII words + CJK character unigrams & bigrams."""
    if not text:
        return []
    tokens: list[str] = []
    for chunk in _TOKEN_RE.findall(text.lower()):
        if "\u4e00" <= chunk[0] <= "\u9fff":
            if len(chunk) == 1:
                tokens.append(chunk)
            else:
                for i in range(len(chunk) - 1):
                    tokens.append(chunk[i : i + 2])
                if len(chunk) <= 4:
                    tokens.append(chunk)
        else:
            if len(chunk) >= 2:
                tokens.append(chunk)
                if chunk.endswith(".exe") and len(chunk) > 4:
                    tokens.append(chunk[:-4])
    return tokens


def _topic_similarity(entry_a: "PlaybookEntry", entry_b: "PlaybookEntry") -> float:
    if normalize_scope(entry_a.scope) != normalize_scope(entry_b.scope):
        return 0.0
    tags_a = {t.strip().lower() for t in entry_a.tags if t.strip()}
    tags_b = {t.strip().lower() for t in entry_b.tags if t.strip()}
    if tags_a and tags_b:
        inter = len(tags_a & tags_b)
        union = len(tags_a | tags_b)
        tag_sim = inter / float(max(1, union))
    else:
        tag_sim = 0.0
    toks_a = set(_tokenize_for_bm25(" ".join(entry_a.tags) + " " + entry_a.rule))
    toks_b = set(_tokenize_for_bm25(" ".join(entry_b.tags) + " " + entry_b.rule))
    if not toks_a or not toks_b:
        return tag_sim
    tok_sim = len(toks_a & toks_b) / float(max(1, min(len(toks_a), len(toks_b))))
    return max(tag_sim, tok_sim * 0.85)


def _fallback_scope_for_remember(rule_body: str, snap: DesktopStateSnapshot) -> str:
    """Deterministic fallback scope when LLM classification is unavailable: never blindly bind fg app."""
    body = (rule_body or "").strip()
    body_low = body.lower()
    if any(k in body[:12] for k in ("全局", "所有软件", "任何时候")):
        return "global"
    fg_proc = (snap.process_name or "").strip().lower()
    if not fg_proc:
        return "global"
    fg_stem = fg_proc[:-4] if fg_proc.endswith(".exe") else fg_proc
    if fg_stem and len(fg_stem) >= 2 and fg_stem in body_low:
        return normalize_scope(fg_proc)
    if any(
        k in body
        for k in ("这个软件", "当前软件", "这个应用", "当前应用", "这个窗口", "当前窗口", "这个网页", "当前网页")
    ):
        return normalize_scope(fg_proc)
    title_toks = [
        t for t in _tokenize_for_bm25(snap.window_title or "")
        if len(t) >= 2 and t not in _GENERIC_TITLE_TOKENS
    ]
    if any(t in body_low for t in title_toks):
        return normalize_scope(fg_proc)
    return "global"


@dataclass
class PlaybookEntry:
    id: str
    scope: str = "global"  # "global" | "app:<proc_or_app>"
    tags: list[str] = field(default_factory=list)
    rule: str = ""
    source: str = "auto"  # "user" (pinned, never auto-expires) | "auto" (distilled post-friction)
    fail_streak: int = 0
    hit_count: int = 0
    created_at: float = 0.0
    last_used_at: float = 0.0
    referenced_paths: list[str] = field(default_factory=list)

    @classmethod
    def from_dict(cls, d: dict[str, Any]) -> "PlaybookEntry | None":
        if not isinstance(d, dict):
            return None
        rule = str(d.get("rule") or "").strip()
        if not rule or contains_pixel_coordinates(rule):
            return None
        eid = str(d.get("id") or "").strip()
        if not eid:
            eid = "pb_" + hashlib.sha256(rule.encode("utf-8")).hexdigest()[:8]
        scope = normalize_scope(str(d.get("scope") or "global"))
        raw_tags = d.get("tags")
        tags = (
            [str(x).strip() for x in raw_tags if str(x).strip()][:8]
            if isinstance(raw_tags, list)
            else []
        )
        src = "user" if str(d.get("source") or "auto").lower() == "user" else "auto"
        now = time.time()
        created = float(d.get("created_at") or now)
        last_used = float(d.get("last_used_at") or created)
        ref_paths = d.get("referenced_paths")
        paths = (
            [str(p).strip() for p in ref_paths if str(p).strip()]
            if isinstance(ref_paths, list)
            else extract_referenced_paths(rule)
        )
        return cls(
            id=eid,
            scope=scope,
            tags=tags,
            rule=rule[:140],
            source=src,
            fail_streak=max(0, int(d.get("fail_streak") or 0)),
            hit_count=max(0, int(d.get("hit_count") or 0)),
            created_at=created,
            last_used_at=last_used,
            referenced_paths=paths,
        )


class PlaybookStore:
    """Persistent thousand-entry Playbook store with BM25 retrieval & 4-tier staleness pruning."""

    def __init__(self, path: Path, *, max_entries: int = MAX_PLAYBOOK_ENTRIES) -> None:
        self.path = Path(path)
        self.max_entries = max(32, int(max_entries))
        self.entries: list[PlaybookEntry] = []
        self._loaded = False
        self._loaded_mtime_ns: int | None = None
        self._loaded_size: int | None = None
        self._external_parse_error = False
        self._consolidate_lock: asyncio.Lock | None = None

    def _stat_signature(self) -> tuple[int, int] | None:
        try:
            st = self.path.stat()
            return (int(st.st_mtime_ns), int(st.st_size))
        except OSError:
            return None

    def get_consolidate_lock(self) -> asyncio.Lock:
        if self._consolidate_lock is None:
            self._consolidate_lock = asyncio.Lock()
        return self._consolidate_lock

    def ensure_loaded(self, *, now: float | None = None) -> None:
        if self._loaded:
            cur_sig = self._stat_signature()
            prev_sig = (
                (self._loaded_mtime_ns, self._loaded_size)
                if (self._loaded_mtime_ns is not None and self._loaded_size is not None)
                else None
            )
            if cur_sig != prev_sig:
                self.reload(now=now)
            return
        self._loaded = True
        self.reload(now=now)

    def reload(self, *, now: float | None = None) -> None:
        self._loaded = True
        sig = self._stat_signature()
        if not self.path.is_file():
            self.entries.clear()
            self._loaded_mtime_ns = None
            self._loaded_size = None
            self._external_parse_error = False
            return
        if sig is not None:
            self._loaded_mtime_ns, self._loaded_size = sig
        try:
            raw = json.loads(self.path.read_text(encoding="utf-8"))
        except Exception:
            # Preserve in-memory entries and suppress auto-overwrite while user is mid-edit with invalid JSON.
            self._external_parse_error = True
            return
        items = raw.get("entries") if isinstance(raw, dict) else (raw if isinstance(raw, list) else [])
        if not isinstance(items, list):
            self._external_parse_error = True
            return
        self._external_parse_error = False
        self.entries.clear()
        seen_ids: set[str] = set()
        for item in items:
            try:
                ent = PlaybookEntry.from_dict(item)
            except Exception:
                continue
            if ent is not None and ent.id not in seen_ids:
                seen_ids.add(ent.id)
                self.entries.append(ent)
        if self.prune_expired_and_cap(now=now):
            self.save()

    def save(self, *, force: bool = False) -> None:
        if self._external_parse_error and not force:
            return
        tmp_path: str | None = None
        try:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            payload = {
                "schema": 1,
                "updated_at": round(time.time(), 3),
                "entries": [asdict(e) for e in self.entries],
            }
            data = json.dumps(payload, ensure_ascii=False, indent=2)
            with tempfile.NamedTemporaryFile(
                mode="w",
                encoding="utf-8",
                dir=str(self.path.parent),
                prefix=f"{self.path.stem}_",
                suffix=".tmp",
                delete=False,
            ) as tf:
                tmp_path = tf.name
                tf.write(data)
                tf.flush()
            os.replace(tmp_path, self.path)
            tmp_path = None
            sig = self._stat_signature()
            if sig is not None:
                self._loaded_mtime_ns, self._loaded_size = sig
            self._external_parse_error = False
        except Exception as exc:
            print(f"[Playbook] WARNING: failed to save {self.path}: {exc}", file=sys.stderr, flush=True)
        finally:
            if tmp_path:
                try:
                    os.unlink(tmp_path)
                except OSError:
                    pass

    def prune_expired_and_cap(self, *, now: float | None = None) -> bool:
        t_now = time.time() if now is None else float(now)
        before = len(self.entries)
        # 1. Lazy 90-day TTL on `auto` entries (`user` entries are permanently protected!).
        kept: list[PlaybookEntry] = [
            e
            for e in self.entries
            if e.source == "user" or (t_now - e.last_used_at) <= AUTO_TTL_SECONDS
        ]
        # 2. Capacity watermark (`MAX_PLAYBOOK_ENTRIES = 1500`): evict coldest `auto` entries first.
        if len(kept) > self.max_entries:
            users = [e for e in kept if e.source == "user"]
            autos = [e for e in kept if e.source != "user"]
            autos.sort(key=lambda e: (-e.fail_streak, e.hit_count, e.last_used_at))
            budget_auto = max(0, self.max_entries - len(users))
            kept = users + (autos[-budget_auto:] if budget_auto > 0 else [])
        changed = len(kept) != before
        self.entries = kept
        return changed

    def clear(self) -> int:
        self.ensure_loaded()
        removed = len(self.entries)
        self.entries.clear()
        self._external_parse_error = False
        self.save(force=True)
        return removed

    def remove_by_id(self, entry_id: str) -> bool:
        self.ensure_loaded()
        cid = (entry_id or "").strip().lstrip("#")
        if not cid:
            return False
        before = len(self.entries)
        self.entries = [e for e in self.entries if e.id != cid]
        if len(self.entries) != before:
            self.save()
            return True
        return False

    def remove_by_query(self, query: str) -> int:
        self.ensure_loaded()
        q = (query or "").strip().lower()
        if not q or (len(q) < 2 and q.isascii()):
            return 0
        q_toks = set(_tokenize_for_bm25(q))
        if not q_toks:
            return 0
        kept: list[PlaybookEntry] = []
        removed = 0
        for e in self.entries:
            label = scope_display_label(e.scope) if normalize_scope(e.scope) != "global" else ""
            hay = f"{label} {' '.join(e.tags)} {e.rule}".lower()
            hay_toks = set(_tokenize_for_bm25(hay))
            if (len(q) >= 2 and q in hay) or q_toks.issubset(hay_toks):
                removed += 1
            else:
                kept.append(e)
        if removed:
            self.entries = kept
            self.save()
        return removed

    def add_or_update(
        self,
        *,
        rule: str,
        scope: str = "global",
        tags: list[str] | None = None,
        source: str = "auto",
        replace_id: str = "",
        now: float | None = None,
    ) -> PlaybookEntry | None:
        self.ensure_loaded(now=now)
        clean_rule = re.sub(r"\s+", " ", (rule or "").strip())
        if len(clean_rule) < 3 or contains_pixel_coordinates(clean_rule):
            return None
        clean_rule = clean_rule[:140]
        norm_sc = normalize_scope(scope)
        clean_tags = [str(t).strip()[:32] for t in (tags or []) if str(t).strip()][:8]
        src = "user" if str(source or "").lower() == "user" else "auto"
        t_now = time.time() if now is None else float(now)
        paths = extract_referenced_paths(clean_rule)

        # 1. Explicit in-place replacement via `replace_id` (`#pb_xxx` or `pb_xxx`).
        rep_id = (replace_id or "").strip().lstrip("#")
        if rep_id:
            for idx, existing in enumerate(self.entries):
                if existing.id == rep_id:
                    # Auto rule cannot silently downgrade or overwrite a user-pinned rule.
                    if existing.source == "user" and src != "user":
                        existing.last_used_at = t_now
                        self.save()
                        return existing
                    updated = PlaybookEntry(
                        id=existing.id,
                        scope=norm_sc,
                        tags=clean_tags or existing.tags,
                        rule=clean_rule,
                        source="user" if (existing.source == "user" or src == "user") else "auto",
                        fail_streak=0,
                        hit_count=existing.hit_count,
                        created_at=existing.created_at,
                        last_used_at=t_now,
                        referenced_paths=paths,
                    )
                    self.entries[idx] = updated
                    self.save()
                    return updated

        # 2. Deterministic near-duplicate deduplication within the same scope.
        norm_rule_low = clean_rule.lower().rstrip("。.!！;；")
        cand_toks = set(_tokenize_for_bm25(clean_rule))
        for idx, existing in enumerate(self.entries):
            if existing.scope != norm_sc:
                continue
            ex_low = existing.rule.lower().rstrip("。.!！;；")
            ex_toks = set(_tokenize_for_bm25(existing.rule))
            overlap = (
                len(cand_toks & ex_toks) / float(max(1, max(len(cand_toks), len(ex_toks))))
                if (cand_toks and ex_toks)
                else 0.0
            )
            if ex_low == norm_rule_low or overlap >= 0.82:
                if existing.source == "user" and src != "user":
                    existing.last_used_at = t_now
                    self.save()
                    return existing
                merged_tags = list(dict.fromkeys([*existing.tags, *clean_tags]))[:8]
                updated = PlaybookEntry(
                    id=existing.id,
                    scope=norm_sc,
                    tags=merged_tags,
                    rule=clean_rule,
                    source="user" if (existing.source == "user" or src == "user") else "auto",
                    fail_streak=0,
                    hit_count=existing.hit_count,
                    created_at=existing.created_at,
                    last_used_at=t_now,
                    referenced_paths=paths,
                )
                self.entries[idx] = updated
                self.save()
                return updated

        seed = f"{norm_sc}|{clean_rule}|{t_now:.3f}"
        eid = "pb_" + hashlib.sha256(seed.encode("utf-8")).hexdigest()[:8]
        created = PlaybookEntry(
            id=eid,
            scope=norm_sc,
            tags=clean_tags,
            rule=clean_rule,
            source=src,
            fail_streak=0,
            hit_count=0,
            created_at=t_now,
            last_used_at=t_now,
            referenced_paths=paths,
        )
        self.entries.append(created)
        self.prune_expired_and_cap(now=t_now)
        self.save()
        return created

    def retrieve_relevant(
        self,
        *,
        goal_text: str,
        snap: DesktopStateSnapshot,
        os_backend: HostOSBackend | None = None,
        exclude_ids: set[str] | None = None,
        top_k: int = MAX_INJECTED_PER_TURN,
        now: float | None = None,
    ) -> list[PlaybookEntry]:
        """Sub-millisecond BM25 + two-level scope/title matcher with `auto`-only path pruning & global quota."""
        self.ensure_loaded(now=now)
        if not self.entries:
            return []

        backend = os_backend or get_host_os_backend()
        excluded = exclude_ids or set()

        # 1ms pre-wake physical filesystem staleness sweep on `auto` entries only (`user` entries never auto-deleted).
        invalid_ids: set[str] = set()
        for e in self.entries:
            if e.id in excluded or e.source == "user":
                continue
            for p in e.referenced_paths:
                if p.startswith(("\\\\", "//")):
                    continue
                exists = backend.path_exists_on_host(p)
                if exists is False:
                    invalid_ids.add(e.id)
                    break
        if invalid_ids:
            self.entries = [e for e in self.entries if e.id not in invalid_ids]
            self.save()
            if not self.entries:
                return []

        fg_proc = (snap.process_name or "").strip().lower()
        fg_proc_stem = fg_proc[:-4] if fg_proc.endswith(".exe") else fg_proc
        fg_title = (snap.window_title or "").strip()
        bg_joined = " ".join(snap.open_windows or ())

        active_procs: set[str] = set()
        if fg_proc:
            active_procs.add(fg_proc)
            if fg_proc_stem:
                active_procs.add(fg_proc_stem)
        for w in snap.open_windows or ():
            m = re.search(r"\(([^()]+)\)(?:\s*\[minimized\])?\s*$", w)
            if m:
                bp = m.group(1).strip().lower()
                active_procs.add(bp)
                if bp.endswith(".exe"):
                    active_procs.add(bp[:-4])

        query_text = f"{goal_text or ''} {fg_title} {fg_proc} {bg_joined}".strip()
        q_tokens = _tokenize_for_bm25(query_text)
        goal_title_tokens = set(_tokenize_for_bm25(f"{goal_text or ''} {fg_title}"))

        # Build lightweight IDF across current entries.
        n_docs = len(self.entries)
        doc_toks_list: list[list[str]] = []
        df: dict[str, int] = {}
        for e in self.entries:
            dtoks = _tokenize_for_bm25(f"{scope_display_label(e.scope)} {' '.join(e.tags)} {e.rule}")
            doc_toks_list.append(dtoks)
            for ut in set(dtoks):
                df[ut] = df.get(ut, 0) + 1
        avgdl = max(1.0, sum(len(d) for d in doc_toks_list) / float(max(1, n_docs)))

        scored: list[tuple[float, PlaybookEntry]] = []
        k1, b_param = 1.5, 0.75
        q_set = set(q_tokens)

        for e, dtoks in zip(self.entries, doc_toks_list):
            if e.id in excluded:
                continue
            sc = normalize_scope(e.scope)
            app_target = sc[4:] if sc.startswith("app:") else ""
            app_stem = app_target[:-4] if app_target.endswith(".exe") else app_target

            # Scope gating: an `app:foo.exe` rule only wakes if `foo` is active OR mentioned in goal/window title!
            app_active = False
            if sc != "global":
                in_active = (app_target in active_procs) or (bool(app_stem) and app_stem in active_procs)
                in_goal = bool(app_stem) and (app_stem in (goal_text or "").lower() or app_stem in fg_title.lower())
                if not in_active and not in_goal:
                    continue
                app_active = True

            # Compute BM25 lexical score over tags + rule + scope.
            tf_map: dict[str, int] = {}
            for t in dtoks:
                if t in q_set:
                    tf_map[t] = tf_map.get(t, 0) + 1
            dl = max(1, len(dtoks))
            bm25 = 0.0
            for t, tf in tf_map.items():
                idf = math.log(1.0 + (n_docs - df.get(t, 0) + 0.5) / (df.get(t, 0) + 0.5))
                bm25 += idf * (tf * (k1 + 1.0)) / (tf + k1 * (1.0 - b_param + b_param * (dl / avgdl)))

            tag_toks = set(_tokenize_for_bm25(" ".join(e.tags)))
            tag_overlap = len(tag_toks & goal_title_tokens) if tag_toks else 0

            # If an `app:` entry has specific sub-scenario tags (e.g. `bilibili` under `msedge.exe`),
            # require at least one tag/rule token match against current goal or window title so unrelated
            # websites in the same browser stay at 0 tokens!
            if sc != "global" and e.tags:
                ignored = {app_target, app_stem, scope_display_label(e.scope).lower()} | _GENERIC_TITLE_TOKENS
                content_toks = set(_tokenize_for_bm25(f"{' '.join(e.tags)} {e.rule}")) - ignored
                if tag_overlap == 0 and len(content_toks & goal_title_tokens) == 0:
                    continue

            if sc == "global":
                if bm25 <= 0.05 and e.source != "user":
                    continue
                base_boost = 1.2 if e.source == "user" else 0.2
            else:
                base_boost = (2.2 if (fg_proc and app_stem and app_stem in fg_proc) else 1.1) if app_active else 0.0

            user_boost = 0.9 if e.source == "user" else 0.0
            health_adj = min(0.6, e.hit_count * 0.08) - (e.fail_streak * 0.9)
            total_score = bm25 + (tag_overlap * 1.6) + base_boost + user_boost + health_adj
            if total_score > 0.35:
                scored.append((total_score, e))

        scored.sort(key=lambda pair: (pair[0], pair[1].last_used_at), reverse=True)
        app_candidate_count = sum(1 for _, e in scored if normalize_scope(e.scope) != "global")
        if app_candidate_count > 0:
            max_global = min(MAX_GLOBAL_PER_TURN, max(1, top_k - min(2, app_candidate_count)))
        else:
            max_global = top_k

        picked: list[PlaybookEntry] = []
        picked_ids: set[str] = set()
        used_chars = 0
        global_picked = 0
        if app_candidate_count > 0:
            app_quota = min(2, app_candidate_count, top_k)
            for _, ent in scored:
                if len(picked) >= app_quota:
                    break
                if normalize_scope(ent.scope) == "global":
                    continue
                line_est = len(ent.rule) + len(ent.scope) + 14
                if picked and used_chars + line_est > MAX_INJECTED_CHARS:
                    continue
                picked.append(ent)
                picked_ids.add(ent.id)
                used_chars += line_est

        for _, ent in scored:
            if len(picked) >= top_k:
                break
            if ent.id in picked_ids:
                continue
            is_global = normalize_scope(ent.scope) == "global"
            if is_global and global_picked >= max_global:
                continue
            line_est = len(ent.rule) + len(ent.scope) + 14
            if picked and used_chars + line_est > MAX_INJECTED_CHARS:
                continue
            picked.append(ent)
            picked_ids.add(ent.id)
            used_chars += line_est
            if is_global:
                global_picked += 1
        return picked

    def settle_task_outcome(
        self,
        injected_ids: set[str],
        *,
        succeeded_cleanly: bool,
        had_stumble: bool = False,
        active_scopes: set[str] | None = None,
        invalidate_ids: set[str] | None = None,
        now: float | None = None,
    ) -> list[str]:
        """Targeted outcome settlement: never punish `user` rules or unrelated `auto` rules on success."""
        if not injected_ids:
            return []
        self.ensure_loaded(now=now)
        t_now = time.time() if now is None else float(now)
        inv = {x.strip().lstrip("#") for x in (invalidate_ids or set()) if x}
        norm_active = {normalize_scope(s) for s in active_scopes} if active_scopes is not None else None
        evicted_ids: list[str] = []
        changed = False
        kept: list[PlaybookEntry] = []

        for e in self.entries:
            if e.id not in injected_ids:
                kept.append(e)
                continue
            if e.source == "user":
                e.hit_count += 1
                e.last_used_at = t_now
                kept.append(e)
                changed = True
                continue
            if e.id in inv:
                evicted_ids.append(e.id)
                changed = True
                continue
            if succeeded_cleanly:
                e.fail_streak = 0
                e.hit_count += 1
                e.last_used_at = t_now
                kept.append(e)
                changed = True
            else:
                if norm_active is None or normalize_scope(e.scope) in norm_active:
                    e.fail_streak += 1
                    changed = True
                    if e.fail_streak >= 2:
                        evicted_ids.append(e.id)
                        continue
                kept.append(e)

        if changed:
            self.entries = kept
            self.save()
        return evicted_ids

    def find_overlapping_topic_cluster(
        self,
        anchor: PlaybookEntry,
        *,
        min_cluster: int = 3,
        auto_only: bool = True,
    ) -> list[PlaybookEntry]:
        """Find `>= min_cluster` entries in the same `(scope, sub-topic)` (defaults to `auto`-only)."""
        self.ensure_loaded()
        cluster: list[PlaybookEntry] = []
        if not auto_only or anchor.source != "user":
            cluster.append(anchor)
        for e in self.entries:
            if e.id == anchor.id or e.scope != anchor.scope:
                continue
            if auto_only and e.source == "user":
                continue
            if _topic_similarity(anchor, e) >= 0.45:
                cluster.append(e)
        return cluster if len(cluster) >= min_cluster else []

    def find_related_user_rules(self, anchor: PlaybookEntry, *, limit: int = 4) -> list[PlaybookEntry]:
        """Return same-scope `user` entries similar to `anchor` as read-only consolidation references."""
        self.ensure_loaded()
        refs: list[PlaybookEntry] = []
        for e in self.entries:
            if e.source != "user" or e.scope != anchor.scope:
                continue
            if e.id == anchor.id or _topic_similarity(anchor, e) >= 0.45:
                refs.append(e)
                if len(refs) >= max(1, int(limit)):
                    break
        return refs

    def replace_cluster_with_consolidated(
        self,
        old_cluster: list[PlaybookEntry],
        merged_rules: list[dict[str, Any]],
        *,
        allow_empty_if_covered: bool = False,
        now: float | None = None,
    ) -> int:
        if not old_cluster:
            return 0
        # Defense in depth: NEVER modify, downgrade, or delete `user` rules during consolidation.
        if any(e.source == "user" for e in old_cluster):
            return 0
        self.ensure_loaded(now=now)
        # Optimistic CAS check: if user cleared Playbook, undid an entry, or edited any entry in
        # `old_cluster` while async consolidation was in-flight, abort without resurrecting stale entries!
        current_by_id = {e.id: (e.rule, e.source) for e in self.entries}
        if any(current_by_id.get(e.id) != (e.rule, e.source) for e in old_cluster):
            return 0
        if not merged_rules:
            if allow_empty_if_covered:
                old_ids = {e.id for e in old_cluster}
                self.entries = [e for e in self.entries if e.id not in old_ids]
                self.save()
                return len(old_cluster)
            return 0
        t_now = time.time() if now is None else float(now)
        scope = old_cluster[0].scope
        max_hits = max((e.hit_count for e in old_cluster), default=0)

        valid_new: list[PlaybookEntry] = []
        for idx, item in enumerate(merged_rules[:2]):
            if not isinstance(item, dict):
                continue
            r_txt = re.sub(r"\s+", " ", str(item.get("rule") or "").strip())[:140]
            if len(r_txt) < 3 or contains_pixel_coordinates(r_txt):
                continue
            raw_t = item.get("tags")
            t_list = (
                [str(x).strip()[:32] for x in raw_t if str(x).strip()][:8]
                if isinstance(raw_t, list)
                else list(old_cluster[0].tags)
            )
            seed = f"merged|{scope}|{r_txt}|{t_now:.3f}|{idx}"
            eid = "pb_" + hashlib.sha256(seed.encode("utf-8")).hexdigest()[:8]
            valid_new.append(
                PlaybookEntry(
                    id=eid,
                    scope=scope,
                    tags=t_list,
                    rule=r_txt,
                    source="auto",
                    fail_streak=0,
                    hit_count=max_hits,
                    created_at=t_now,
                    last_used_at=t_now,
                    referenced_paths=extract_referenced_paths(r_txt),
                )
            )
        if not valid_new:
            return 0
        old_ids = {e.id for e in old_cluster}
        self.entries = [e for e in self.entries if e.id not in old_ids] + valid_new
        self.save()
        return len(valid_new)


def format_playbook_note(entries: list[PlaybookEntry]) -> str:
    if not entries:
        return ""
    parts = [f"[#{e.id} {scope_display_label(e.scope)}] {e.rule}" for e in entries]
    return "[Playbook Hints] " + " | ".join(parts)


@dataclass
class _PlaybookMemoryWindowState:
    injected_ids: set[str] = field(default_factory=set)
    last_prefix_epoch: int = -1
    pending_ephemeral_key: tuple[str, int | None] | None = None
    pending_ephemeral_output: str | None = None
    pending_ephemeral_ids: set[str] = field(default_factory=set)
    pending_ephemeral_snapshots: dict[str, tuple[str, str, str]] = field(default_factory=dict)


@dataclass
class _PlaybookTaskContext:
    goal_text: str = ""
    user_requested_remember: bool = False
    reflect_rounds: int = 0
    reflect_replan_count: int = 0
    had_loop_or_3strike: bool = False
    had_action_error: bool = False
    used_bash_or_recall: bool = False
    active_scopes: set[str] = field(default_factory=set)
    observed_windows: list[str] = field(default_factory=list)
    action_log: list[str] = field(default_factory=list)
    stumble_notes: list[str] = field(default_factory=list)
    reflection_notes: list[str] = field(default_factory=list)
    tool_notes: list[str] = field(default_factory=list)
    task_injected_ids: set[str] = field(default_factory=set)
    task_injected_snapshots: dict[str, tuple[str, str, str]] = field(default_factory=dict)

    def should_distill_auto(self) -> bool:
        return bool(
            self.had_loop_or_3strike
            or self.had_action_error
            or self.used_bash_or_recall
            or (self.reflect_rounds >= 3 and self.reflect_replan_count >= 2)
        )


_MEMORY_WINDOW_STATES: "weakref.WeakKeyDictionary[Any, _PlaybookMemoryWindowState]" = weakref.WeakKeyDictionary()
_FALLBACK_WINDOW_STATE = _PlaybookMemoryWindowState()
_ACTIVE_TASK_CTX: contextvars.ContextVar[_PlaybookTaskContext | None] = contextvars.ContextVar(
    "_pf_playbook_task_ctx",
    default=None,
)


def _record_snap(tctx: _PlaybookTaskContext, snap: DesktopStateSnapshot) -> None:
    proc = (snap.process_name or "").strip().lower()
    title = (snap.window_title or "").strip()
    if proc:
        tctx.active_scopes.add(normalize_scope(proc))
    label = f"{proc}: {title[:60]}" if (proc and title) else (proc or title[:60])
    if label and label not in tctx.observed_windows and len(tctx.observed_windows) < 8:
        tctx.observed_windows.append(label)


def _get_window_state(memory: Any) -> _PlaybookMemoryWindowState:
    if memory is None:
        return _FALLBACK_WINDOW_STATE
    st = _MEMORY_WINDOW_STATES.get(memory)
    if st is None:
        st = _PlaybookMemoryWindowState()
        _MEMORY_WINDOW_STATES[memory] = st
    turns = getattr(memory, "_turns", None)
    epoch = int(getattr(memory, "_prefix_epoch", 0))
    if isinstance(turns, list) and len(turns) == 0:
        st.injected_ids.clear()
        st.pending_ephemeral_key = None
        st.pending_ephemeral_output = None
        st.pending_ephemeral_ids.clear()
        st.pending_ephemeral_snapshots.clear()
    elif st.last_prefix_epoch >= 0 and epoch != st.last_prefix_epoch:
        # Epoch bumped (could be image pruning OR compaction): rescan surviving user turns instead of wiping blindly.
        if isinstance(turns, list):
            rescanned: set[str] = set()
            for t in turns:
                if getattr(t, "role", "") == "user":
                    rescanned.update(_PB_HINT_ID_RE.findall(str(getattr(t, "text", "") or "")))
            st.injected_ids = rescanned
        else:
            st.injected_ids.clear()
    st.last_prefix_epoch = epoch
    return st


def _extract_goal_from_turn_text(text: str) -> str:
    for pat in (
        r"New user request \([^)]+\):\s*(.+)",
        r"Overall Persistent Goal:\s*(.+)",
        r"Goal:\s*(.+)",
    ):
        m = re.search(pat, text)
        if m:
            return m.group(1).strip()
    return ""


async def distill_task_experience_async(
    store: PlaybookStore,
    tctx: _PlaybookTaskContext,
    reflect_llm: Any,
) -> dict[str, Any]:
    """Post-task isolated text-only distiller (zero screenshots, `reasoning_effort='disabled'`)."""
    empty: dict[str, Any] = {"upsert": [], "invalidate_ids": []}
    if reflect_llm is None:
        return empty

    windows_txt = "; ".join(tctx.observed_windows) or "(unknown)"
    actions_txt = "\n".join(f"- {a}" for a in tctx.action_log[-14:]) or "- (none)"
    stumble_txt = "\n".join(f"- {s}" for s in tctx.stumble_notes[-8:]) or "- (none)"
    reflect_txt = "\n".join(f"- {r}" for r in tctx.reflection_notes[-6:]) or "- (none)"
    tools_txt = "\n".join(f"- {t}" for t in tctx.tool_notes[-6:]) or "- (none)"
    injected_lines = [
        f"- [#{eid} {sc}, source={src}] {rule}"
        for eid, (sc, src, rule) in sorted(tctx.task_injected_snapshots.items())
    ]
    injected_txt = "\n".join(injected_lines) or "- (none)"

    user_prompt = (
        f"Goal: {tctx.goal_text}\n"
        f"User explicitly asked to remember: {'yes' if tctx.user_requested_remember else 'no'}\n"
        f"Observed windows/processes: {windows_txt}\n"
        f"Injected Playbook hints used during this task:\n{injected_txt}\n"
        f"Executed actions:\n{actions_txt}\n"
        f"Obstacles/errors/loop signals:\n{stumble_txt}\n"
        f"Planner reflection rounds:\n{reflect_txt}\n"
        f"Tool results (bash/recall):\n{tools_txt}\n\n"
        "Extract ONLY genuinely reusable cross-session desktop procedures or explicit user preferences.\n"
        "Rules:\n"
        "1. If the obstacle was just a one-off typo/misclick, slow loading, or transient content with NO reusable "
        'pattern for future sessions, you MUST return {"upsert": [], "invalidate_ids": []}.\n'
        "2. Do NOT include raw pixel coordinates (e.g. click 540 320, (540, 320), x=540). Each rule must be <=90 chars "
        "(full local paths are allowed when essential).\n"
        "3. Set `scope` accurately to `app:<process.exe>` (when specific to an app) or `global`; do NOT blindly copy "
        "an unrelated foreground process.\n"
        "4. Include bilingual/alias keywords in `tags` (e.g. [\"bilibili\", \"B站\", \"弹幕\"]).\n"
        "5. If a new rule updates or corrects an existing injected hint above, set `replace_id` to its `pb_xxxx` ID.\n"
        "6. Only add an ID to `invalidate_ids` when this task proved an injected `auto` hint above is outdated or "
        "misleading and has no replacement (never invalidate `source=user` entries).\n"
        'Return strict JSON ONLY: {"upsert": [{"scope": "app:proc.exe or global", "tags": ["..."], '
        '"rule": "...", "replace_id": "", "source": "auto|user"}], "invalidate_ids": []}'
    )
    try:
        res = await asyncio.wait_for(
            invoke_isolated_json_llm(
                reflect_llm,
                [
                    {"role": "system", "content": "You distill desktop task logs into concise, strict JSON playbook updates."},
                    {"role": "user", "content": user_prompt},
                ],
                session_suffix="distill",
                reasoning_effort="disabled",
            ),
            timeout=15.0,
        )
        if res is None:
            return empty
        raw = str(getattr(res, "content", "") or "").strip()
        obj = _extract_json_dict_with_key(raw, "upsert") or _extract_json_dict_with_key(raw, "invalidate_ids")
        if not isinstance(obj, dict):
            return empty
        raw_up = obj.get("upsert")
        raw_inv = obj.get("invalidate_ids")
        clean_up: list[dict[str, Any]] = []
        if isinstance(raw_up, list):
            for item in raw_up[:2]:
                if not isinstance(item, dict):
                    continue
                r_txt = str(item.get("rule") or "").strip()
                if len(r_txt) < 3 or contains_pixel_coordinates(r_txt):
                    continue
                raw_tags = item.get("tags")
                tags = (
                    [str(t).strip()[:32] for t in raw_tags if str(t).strip()][:8]
                    if isinstance(raw_tags, list)
                    else []
                )
                raw_src = str(item.get("source") or "").strip().lower()
                clean_up.append(
                    {
                        "scope": normalize_scope(str(item.get("scope") or "global")),
                        "tags": tags,
                        "rule": r_txt[:140],
                        "replace_id": str(item.get("replace_id") or "").strip().lstrip("#"),
                        "source": raw_src if raw_src in ("user", "auto") else "",
                    }
                )
        clean_inv = (
            [str(x).strip().lstrip("#") for x in raw_inv if str(x).strip()]
            if isinstance(raw_inv, list)
            else []
        )
        return {"upsert": clean_up, "invalidate_ids": clean_inv}
    except asyncio.CancelledError:
        raise
    except Exception:
        return empty


async def distill_explicit_remember_async(
    store: PlaybookStore,
    rule_body: str,
    snap: DesktopStateSnapshot,
    reflect_llm: Any,
    *,
    timeout_s: float = 4.0,
) -> dict[str, Any] | None:
    """Classify an explicit user remember directive (persistent habit vs transient info, target scope & tags)."""
    if reflect_llm is None:
        return None
    store.ensure_loaded()
    q_toks = set(_tokenize_for_bm25(rule_body))
    ranked_existing: list[tuple[int, PlaybookEntry]] = []
    for e in store.entries:
        e_toks = set(_tokenize_for_bm25(f"{scope_display_label(e.scope)} {' '.join(e.tags)} {e.rule}"))
        ov = len(q_toks & e_toks)
        if ov > 0:
            ranked_existing.append((ov, e))
    ranked_existing.sort(key=lambda pair: (pair[0], pair[1].last_used_at), reverse=True)
    ref_lines = [
        f"- [#{e.id} {e.scope}, source={e.source}] {e.rule}"
        for _, e in ranked_existing[:5]
    ]
    refs_txt = "\n".join(ref_lines) or "- (none)"
    fg_desc = f"{snap.process_name or 'unknown'} | {snap.window_title or ''}".strip()

    user_prompt = (
        f"User utterance to remember: {rule_body}\n"
        f"Current foreground window when user spoke: {fg_desc}\n"
        f"Related existing playbook rules:\n{refs_txt}\n\n"
        "Classify this utterance into strict JSON:\n"
        "1. Set `is_persistent_habit=false` if it refers to transient/current-screen info (e.g. a temporary error, "
        "verification code, number, or something to send to someone later) rather than a reusable preference/habit.\n"
        "2. Do NOT blindly bind `scope` to the foreground process when the user spoke! Only use `app:<process.exe>` "
        "when the rule clearly applies to a specific application (e.g. Bilibili -> `app:msedge.exe` if browsing or "
        "`global` if cross-browser); otherwise use `global`.\n"
        "3. Provide concise bilingual/alias keywords in `tags`.\n"
        "4. If this updates an existing related rule above, set `replace_id` to its `pb_xxxx` ID.\n"
        "5. Never include raw pixel coordinates; keep `rule` <=90 chars.\n"
        'Return strict JSON ONLY: {"is_persistent_habit": true, "scope": "app:proc.exe or global", '
        '"tags": ["..."], "rule": "...", "replace_id": ""}'
    )
    try:
        res = await asyncio.wait_for(
            invoke_isolated_json_llm(
                reflect_llm,
                [
                    {"role": "system", "content": "You classify user memory directives into strict JSON."},
                    {"role": "user", "content": user_prompt},
                ],
                session_suffix="remember",
                reasoning_effort="disabled",
            ),
            timeout=timeout_s,
        )
        if res is None:
            return None
        raw = str(getattr(res, "content", "") or "").strip()
        obj = _extract_json_dict_with_key(raw, "is_persistent_habit")
        if not isinstance(obj, dict) or not isinstance(obj.get("is_persistent_habit"), bool):
            return None
        raw_tags = obj.get("tags")
        tags = (
            [str(t).strip()[:32] for t in raw_tags if str(t).strip()][:8]
            if isinstance(raw_tags, list)
            else []
        )
        return {
            "is_persistent_habit": bool(obj["is_persistent_habit"]),
            "scope": normalize_scope(str(obj.get("scope") or "global")),
            "tags": tags,
            "rule": str(obj.get("rule") or rule_body).strip()[:140],
            "replace_id": str(obj.get("replace_id") or "").strip().lstrip("#"),
        }
    except asyncio.CancelledError:
        raise
    except Exception:
        return None


async def consolidate_topic_cluster_async(
    store: PlaybookStore,
    anchor: PlaybookEntry,
    reflect_llm: Any,
) -> int:
    """Idle background text-only consolidation for `>=3` same-topic `auto` fragments (`user` read-only)."""
    if reflect_llm is None:
        return 0
    async with store.get_consolidate_lock():
        cluster = store.find_overlapping_topic_cluster(anchor, min_cluster=3, auto_only=True)
        if not cluster:
            return 0
        user_refs = store.find_related_user_rules(anchor, limit=4)

        rules_dump = "\n".join(
            f"- (auto, tags={e.tags}) {e.rule}"
            for e in cluster
        )
        user_block = ""
        if user_refs:
            user_lines = "\n".join(f"- (user read-only, tags={e.tags}) {e.rule}" for e in user_refs)
            user_block = (
                "\nPinned read-only user rules in this same topic (NEVER modify these; if the auto notes below "
                "are completely redundant with them, return {\"rules\": []}):\n"
                f"{user_lines}\n"
            )
        prompt = (
            f"Merge and deduplicate these overlapping auto GUI playbook notes for `{cluster[0].scope}` into 1 or 2 "
            "concise, coordinate-free rules (each <=90 chars, keep newest reliable behavior and bilingual/alias tags, "
            "drop generic filler). "
            'Return strict JSON ONLY: {"rules": [{"tags": ["..."], "rule": "..."}]}\n'
            f"{user_block}"
            f"Auto notes to compact:\n{rules_dump}"
        )
        try:
            res = await asyncio.wait_for(
                invoke_isolated_json_llm(
                    reflect_llm,
                    [
                        {"role": "system", "content": "You compact duplicate auto desktop playbook notes into strict JSON."},
                        {"role": "user", "content": prompt},
                    ],
                    session_suffix="consolidate",
                    reasoning_effort="disabled",
                ),
                timeout=15.0,
            )
            if res is None:
                return 0
            raw = str(getattr(res, "content", "") or "").strip()
            obj = _extract_json_dict_with_key(raw, "rules")
            merged = obj.get("rules") if isinstance(obj, dict) else None
            if isinstance(merged, list):
                return store.replace_cluster_with_consolidated(
                    cluster,
                    merged,
                    allow_empty_if_covered=bool(user_refs),
                )
        except asyncio.CancelledError:
            raise
        except Exception:
            return 0
        return 0


class PlaybookPlugin(BridgePlugin):
    """Host-side thousand-entry two-level Playbook with BM25 Delta retrieval, async distiller, & auto-metabolism."""

    name = "playbook"

    def _get_store(self, bridge: Any) -> PlaybookStore:
        if bridge is not None and getattr(bridge, "_playbook_store", None) is not None:
            return bridge._playbook_store
        backend = (
            getattr(bridge, "os_backend", None)
            if bridge is not None and getattr(bridge, "os_backend", None) is not None
            else get_host_os_backend()
        )
        custom_path = getattr(bridge, "playbook_path", None) if bridge is not None else None
        path = Path(custom_path) if custom_path else (backend.get_playfast_data_dir() / "agent_playbook.json")
        store = PlaybookStore(path)
        if bridge is not None:
            bridge._playbook_store = store
        return store

    def _emit_ws_event(self, bridge: Any, etype: str, data: dict[str, Any]) -> None:
        if bridge is None or getattr(bridge, "writer", None) is None:
            return
        try:
            bridge.writer.send_json(1, {"type": etype, "data": data})  # MSG_WS_JSON = 1
        except Exception:
            pass

    def _track_bg_task(self, bridge: Any, task: asyncio.Task[Any]) -> None:
        if bridge is None:
            _FALLBACK_BG_TASKS.add(task)
            task.add_done_callback(_FALLBACK_BG_TASKS.discard)
            return
        bg_tasks = getattr(bridge, "_playbook_bg_tasks", None)
        if not isinstance(bg_tasks, set):
            bg_tasks = set()
            bridge._playbook_bg_tasks = bg_tasks
        bg_tasks.add(task)
        task.add_done_callback(bg_tasks.discard)

    def _cancel_pending_consolidation(self, bridge: Any) -> None:
        if bridge is None:
            return
        task = getattr(bridge, "_playbook_consolidate_task", None)
        if task is not None and not task.done():
            task.cancel()
        bridge._playbook_consolidate_task = None

    def _schedule_idle_consolidation(
        self,
        bridge: Any,
        store: PlaybookStore,
        anchor: PlaybookEntry,
        ref_llm: Any,
    ) -> None:
        if not store.find_overlapping_topic_cluster(anchor, min_cluster=3, auto_only=True):
            return
        self._cancel_pending_consolidation(bridge)
        debounce_s = max(
            0.0,
            float(getattr(bridge, "playbook_consolidate_debounce_s", CONSOLIDATE_IDLE_DEBOUNCE_SECONDS))
            if bridge is not None
            else CONSOLIDATE_IDLE_DEBOUNCE_SECONDS,
        )
        expected_seq = int(getattr(bridge, "_playbook_goal_seq", 0)) if bridge is not None else 0

        async def _debounced_consolidate() -> None:
            try:
                if debounce_s > 0.0:
                    await asyncio.sleep(debounce_s)
                if bridge is not None:
                    if int(getattr(bridge, "_playbook_active_goals", 0)) > 0:
                        return
                    if int(getattr(bridge, "_playbook_goal_seq", 0)) != expected_seq:
                        return
                merged_n = await consolidate_topic_cluster_async(store, anchor, ref_llm)
                if merged_n > 0:
                    self._emit_ws_event(
                        bridge,
                        "playbook.updated",
                        {"count": len(store.entries), "consolidated": merged_n, "cleared": False},
                    )
            except asyncio.CancelledError:
                return
            finally:
                if bridge is not None and getattr(bridge, "_playbook_consolidate_task", None) is asyncio.current_task():
                    bridge._playbook_consolidate_task = None

        try:
            task = asyncio.get_running_loop().create_task(_debounced_consolidate())
            if bridge is not None:
                bridge._playbook_consolidate_task = task
        except RuntimeError:
            pass

    async def wait_background_tasks(self, bridge: Any, *, include_consolidation: bool = False) -> None:
        """Deterministically await background distillation (and optionally debounced consolidation) tasks."""
        if bridge is None:
            return
        while True:
            bg = getattr(bridge, "_playbook_bg_tasks", None)
            pending = [t for t in list(bg or ()) if not t.done()]
            if not pending:
                break
            await asyncio.gather(*pending, return_exceptions=True)
        if include_consolidation:
            cons = getattr(bridge, "_playbook_consolidate_task", None)
            if cons is not None and not cons.done():
                try:
                    await cons
                except asyncio.CancelledError:
                    pass

    def install_upstream_hooks(self, manager: PluginManager) -> None:
        import skydive_agent.agent.reflector as reflector_mod
        import skydive_agent.agent.runtime as runtime_mod
        from .action_guard import _RUNTIME_STATES as _GUARD_STATES

        plugin_self = self

        def _get_backend(b: Any) -> HostOSBackend:
            return (
                getattr(b, "os_backend", None)
                if (b is not None and getattr(b, "os_backend", None) is not None)
                else get_host_os_backend()
            )

        def _record_decision(tctx: _PlaybookTaskContext, report: Any) -> None:
            tctx.reflect_rounds += 1
            dec = getattr(report, "decision", None)
            if dec is None:
                return
            done = bool(getattr(dec, "task_completed", False))
            cont = bool(getattr(dec, "should_continue", False))
            plan = str(getattr(dec, "next_action_plan", "") or "").strip()
            if cont and plan:
                tctx.reflect_replan_count += 1
            summary = f"round {tctx.reflect_rounds}: done={done}, continue={cont}"
            if plan:
                summary += f", plan={plan[:140]}"
            if len(tctx.reflection_notes) < 6:
                tctx.reflection_notes.append(summary)

        # 1. Pure read-only telemetry hooks on `PostActionReflector` (ZERO prompt mutation!).
        orig_reflect_eval = reflector_mod.PostActionReflector.evaluate
        orig_reflect_bash = reflector_mod.PostActionReflector.evaluate_with_bash
        orig_reflect_recall = reflector_mod.PostActionReflector.evaluate_with_recall

        async def _patched_reflect_evaluate(self_ref: Any, *r_args: Any, **r_kwargs: Any) -> Any:
            tctx = _ACTIVE_TASK_CTX.get()
            if tctx is not None:
                snap_ev = await asyncio.to_thread(_get_backend(manager.active_bridge).query_desktop_state)
                _record_snap(tctx, snap_ev)
                action_results = r_kwargs.get("action_results") or []
                for res in action_results:
                    cmd_raw = str(getattr(getattr(res, "command", None), "raw", "") or "")
                    ok = bool(getattr(res, "ok", True))
                    err = str(getattr(res, "error", "") or "")
                    entry = f"{cmd_raw[:70]} -> {'ok' if ok else 'err: ' + err[:80]}"
                    tctx.action_log.append(entry)
                    if len(tctx.action_log) > 14:
                        del tctx.action_log[:-14]
                    if not ok:
                        tctx.had_action_error = True
                        if len(tctx.stumble_notes) < 8:
                            tctx.stumble_notes.append(f"action_error: {entry}")
                loop_note = str(r_kwargs.get("loop_note") or "").strip()
                frame_warn = str(r_kwargs.get("frame_warning") or "")
                is_repeating_loop = "repeating loop" in loop_note.lower()
                is_three_strike = "[3-Strike No-Effect Guard]" in frame_warn
                if is_repeating_loop or is_three_strike:
                    tctx.had_loop_or_3strike = True
                    note = (loop_note if is_repeating_loop else "3-strike no-effect guard")[:200]
                    if note not in tctx.stumble_notes and len(tctx.stumble_notes) < 8:
                        tctx.stumble_notes.append(note)

            report = await orig_reflect_eval(self_ref, *r_args, **r_kwargs)
            if tctx is not None:
                _record_decision(tctx, report)
            return report

        async def _patched_reflect_bash(self_ref: Any, *r_args: Any, **r_kwargs: Any) -> Any:
            tctx = _ACTIVE_TASK_CTX.get()
            if tctx is not None:
                tctx.used_bash_or_recall = True
                snap_tool = await asyncio.to_thread(_get_backend(manager.active_bridge).query_desktop_state)
                _record_snap(tctx, snap_tool)
                bash_res = r_kwargs.get("bash_result")
                if bash_res is not None:
                    cmd = str(getattr(bash_res, "command", "") or "")[:100]
                    rc = getattr(bash_res, "exit_code", None)
                    out_snip = str(getattr(bash_res, "stdout", "") or getattr(bash_res, "stderr", "") or "").strip()
                    out_snip = re.sub(r"\s+", " ", out_snip)[:220]
                    if len(tctx.tool_notes) < 6:
                        tctx.tool_notes.append(f"bash `{cmd}` exit={rc}: {out_snip}")

            report = await orig_reflect_bash(self_ref, *r_args, **r_kwargs)
            if tctx is not None:
                _record_decision(tctx, report)
            return report

        async def _patched_reflect_recall(self_ref: Any, *r_args: Any, **r_kwargs: Any) -> Any:
            tctx = _ACTIVE_TASK_CTX.get()
            if tctx is not None:
                tctx.used_bash_or_recall = True
                snap_tool = await asyncio.to_thread(_get_backend(manager.active_bridge).query_desktop_state)
                _record_snap(tctx, snap_tool)
                recalled = r_kwargs.get("recalled")
                if recalled is not None:
                    r_desc = str(getattr(recalled, "range_desc", "") or "")
                    kw = str(getattr(recalled, "keyword", "") or "")
                    matched = int(getattr(recalled, "total_matched_lines", 0) or 0)
                    if len(tctx.tool_notes) < 6:
                        tctx.tool_notes.append(f"recall range={r_desc!r} kw={kw!r} matched={matched}")

            report = await orig_reflect_recall(self_ref, *r_args, **r_kwargs)
            if tctx is not None:
                _record_decision(tctx, report)
            return report

        reflector_mod.PostActionReflector.evaluate = _patched_reflect_evaluate
        reflector_mod.PostActionReflector.evaluate_with_bash = _patched_reflect_bash
        reflector_mod.PostActionReflector.evaluate_with_recall = _patched_reflect_recall

        # 2. Hook `SkyDiveRuntime._run_goal` for:
        #    - Explicit user voice/text `记住：...` / `忘掉关于...的经验` handling (smart transient/scope classification);
        #    - Targeted outcome settlement (no collective punishment on success);
        #    - Post-task async text-only distillation & debounced idle `auto`-only consolidation.
        orig_run_goal = runtime_mod.SkyDiveRuntime._run_goal

        async def _patched_run_goal(self_rt: Any, goal: str, *args: Any, **kwargs: Any) -> dict[str, Any]:
            if kwargs.get("early_partial") or kwargs.get("proactive_watch"):
                return await orig_run_goal(self_rt, goal, *args, **kwargs)

            b = manager.active_bridge
            enabled = bool(getattr(b, "playbook_enabled", True)) if b is not None else True
            goal_clean = (goal or "").strip()
            backend = _get_backend(b)
            ref_llm = getattr(getattr(self_rt, "reflector", None), "llm", None) or getattr(self_rt, "llm", None)

            if b is not None:
                b._playbook_active_goals = int(getattr(b, "_playbook_active_goals", 0)) + 1
                b._playbook_goal_seq = int(getattr(b, "_playbook_goal_seq", 0)) + 1
                plugin_self._cancel_pending_consolidation(b)

            is_transient_remember = bool(goal_clean and _TRANSIENT_REMEMBER_RE.search(goal_clean))
            force_skip_user_remember = False
            entered_main_goal = False

            try:
                if enabled and goal_clean:
                    store = plugin_self._get_store(b)

                    # Explicit "forget" directive (only short-circuit when entries removed or explicitly referencing playbook/经验手册).
                    m_forget = _USER_FORGET_RE.match(goal_clean)
                    if m_forget:
                        target_q = (
                            m_forget.group(1) or m_forget.group(2) or m_forget.group(3) or ""
                        ).strip()
                        if not target_q:
                            target_q = re.sub(
                                r"^\s*(?:请\s*)?(?:帮我\s*)?(?:忘掉|忘记)\s*(?:这条|刚才(?:记)?的|之前(?:记)?的|关于)?",
                                "",
                                goal_clean,
                            ).strip()
                            target_q = re.sub(r"(?:的)?(?:记忆|规则|经验手册|经验|playbook)\s*[。！!？?]*\s*$", "", target_q).strip()
                        removed = store.remove_by_query(target_q) if target_q else 0
                        explicit_pb_kw = ("playbook" in goal_clean.lower()) or ("经验手册" in goal_clean)
                        if removed > 0 or explicit_pb_kw:
                            try:
                                plugin_self._emit_ws_event(
                                    b,
                                    "playbook.updated",
                                    {"count": len(store.entries), "removed": removed, "cleared": False},
                                )
                                msg = (
                                    f"已清除 {removed} 条与「{target_q}」相关的经验。"
                                    if removed
                                    else f"未找到与「{target_q}」相关的经验。"
                                )
                                await self_rt._emit("assistant.reply", step=0, source="verification", text=msg)
                                await self_rt._emit("task.completed", status="completed", goal=goal_clean, total_steps=0)
                                return {
                                    "status": "completed",
                                    "goal": goal_clean,
                                    "total_steps": 0,
                                    "steps": 0,
                                    "playbook_action": "forget",
                                    "removed": removed,
                                }
                            finally:
                                self_rt.last_action_finished_at = time.monotonic()
                                self_rt._state = "idle"
                                self_rt._current_goal = None

                    # Explicit "remember" directive (classify first; skip transient & compound action requests).
                    m_rem = _USER_REMEMBER_RE.match(goal_clean)
                    if m_rem and not is_transient_remember:
                        rule_body = (m_rem.group(1) or "").strip()
                        if not _COMPOUND_ACTION_TAIL_RE.search(rule_body):
                            snap = await asyncio.to_thread(backend.query_desktop_state)
                            classified = await distill_explicit_remember_async(store, rule_body, snap, ref_llm)
                            if classified is not None and classified.get("is_persistent_habit") is False:
                                force_skip_user_remember = True
                            else:
                                try:
                                    if classified is not None:
                                        eff_scope = str(classified.get("scope") or "global")
                                        eff_tags = list(classified.get("tags") or []) or _tokenize_for_bm25(rule_body)[:6]
                                        eff_rule = str(classified.get("rule") or rule_body).strip()
                                        eff_rep_id = str(classified.get("replace_id") or "")
                                    else:
                                        eff_scope = _fallback_scope_for_remember(rule_body, snap)
                                        eff_tags = _tokenize_for_bm25(rule_body)[:6]
                                        eff_rule = rule_body
                                        eff_rep_id = ""
                                    saved = store.add_or_update(
                                        rule=eff_rule,
                                        scope=eff_scope,
                                        tags=eff_tags,
                                        source="user",
                                        replace_id=eff_rep_id,
                                    )
                                    if saved is not None:
                                        plugin_self._emit_ws_event(
                                            b,
                                            "playbook.learned",
                                            {
                                                "id": saved.id,
                                                "scope": saved.scope,
                                                "label": scope_display_label(saved.scope),
                                                "rule": saved.rule,
                                                "source": "user",
                                                "count": len(store.entries),
                                            },
                                        )
                                        reply = f"已记住（{scope_display_label(saved.scope)}）：{saved.rule}"
                                    else:
                                        reply = "未能保存该经验（请避免直接包含具体屏幕像素坐标，改用语义描述）。"
                                    await self_rt._emit("assistant.reply", step=0, source="verification", text=reply)
                                    await self_rt._emit("task.completed", status="completed", goal=goal_clean, total_steps=0)
                                    return {
                                        "status": "completed",
                                        "goal": goal_clean,
                                        "total_steps": 0,
                                        "steps": 0,
                                        "playbook_action": "remember",
                                    }
                                finally:
                                    self_rt.last_action_finished_at = time.monotonic()
                                    self_rt._state = "idle"
                                    self_rt._current_goal = None

                entered_main_goal = True
                tctx = _PlaybookTaskContext(
                    goal_text=goal_clean,
                    user_requested_remember=bool(
                        enabled
                        and goal_clean
                        and not is_transient_remember
                        and not force_skip_user_remember
                        and _COMPOUND_USER_REMEMBER_RE.search(goal_clean)
                    ),
                )
                _record_snap(tctx, await asyncio.to_thread(backend.query_desktop_state))
                tok = _ACTIVE_TASK_CTX.set(tctx)
                result: dict[str, Any] = {}
                was_cancelled = False
                try:
                    result = await orig_run_goal(self_rt, goal, *args, **kwargs)
                    return result
                except asyncio.CancelledError:
                    was_cancelled = True
                    raise
                finally:
                    _ACTIVE_TASK_CTX.reset(tok)
                    _record_snap(tctx, await asyncio.to_thread(backend.query_desktop_state))
                    if enabled:
                        guard_st = _GUARD_STATES.get(self_rt)
                        if guard_st is not None:
                            if (
                                guard_st.task_stumbled
                                or bool(guard_st.forced_reflect_reason)
                                or bool(guard_st.forced_reflect_notes)
                            ):
                                tctx.had_loop_or_3strike = True
                            for gn in guard_st.forced_reflect_notes:
                                if gn not in tctx.stumble_notes and len(tctx.stumble_notes) < 8:
                                    tctx.stumble_notes.append(gn)

                        status_low = str(result.get("status") or "").strip().lower()
                        task_succeeded = (not was_cancelled) and (status_low == "completed")
                        goal_round_relay = (
                            status_low == "max_steps"
                            and str(getattr(b, "goal_state", "") or "").strip().lower() == "running"
                        )
                        task_aborted_or_paused = was_cancelled or goal_round_relay or status_low in (
                            "",
                            "stopped",
                            "cancelled",
                            "canceled",
                            "paused",
                            "interrupted",
                        )
                        task_genuinely_failed = (not task_succeeded) and (not task_aborted_or_paused)
                        needs_distill = task_succeeded and (
                            tctx.user_requested_remember or tctx.should_distill_auto()
                        )
                        store = plugin_self._get_store(b)

                        if not needs_distill:
                            if tctx.task_injected_ids and (task_succeeded or task_genuinely_failed):
                                evicted = store.settle_task_outcome(
                                    tctx.task_injected_ids,
                                    succeeded_cleanly=task_succeeded,
                                    had_stumble=(tctx.had_loop_or_3strike or tctx.had_action_error),
                                    active_scopes=tctx.active_scopes,
                                )
                                if evicted:
                                    plugin_self._emit_ws_event(
                                        b,
                                        "playbook.updated",
                                        {"count": len(store.entries), "evicted_ids": evicted, "cleared": False},
                                    )
                        else:
                            async def _bg_distill_and_settle() -> None:
                                distilled: dict[str, Any] = {"upsert": [], "invalidate_ids": []}
                                try:
                                    distilled = await distill_task_experience_async(store, tctx, ref_llm)
                                except asyncio.CancelledError:
                                    raise
                                except Exception:
                                    distilled = {"upsert": [], "invalidate_ids": []}

                                raw_inv = distilled.get("invalidate_ids") or []
                                valid_inv = {
                                    iid
                                    for iid in raw_inv
                                    if iid in tctx.task_injected_ids
                                    and tctx.task_injected_snapshots.get(iid, ("", "auto", ""))[1] != "user"
                                }
                                if tctx.task_injected_ids:
                                    evicted = store.settle_task_outcome(
                                        tctx.task_injected_ids,
                                        succeeded_cleanly=True,
                                        had_stumble=(tctx.had_loop_or_3strike or tctx.had_action_error),
                                        active_scopes=tctx.active_scopes,
                                        invalidate_ids=valid_inv,
                                    )
                                    if evicted:
                                        plugin_self._emit_ws_event(
                                            b,
                                            "playbook.updated",
                                            {"count": len(store.entries), "evicted_ids": evicted, "cleared": False},
                                        )

                                user_pinned_used = False
                                last_saved: PlaybookEntry | None = None
                                for item in (distilled.get("upsert") or [])[:2]:
                                    req_src = str(item.get("source") or "").strip().lower()
                                    if tctx.user_requested_remember and not user_pinned_used and req_src != "auto":
                                        item_src = "user"
                                        user_pinned_used = True
                                    else:
                                        item_src = "auto"
                                    rep_id = str(item.get("replace_id") or "").strip().lstrip("#")
                                    if item_src == "auto" and rep_id and rep_id not in tctx.task_injected_ids:
                                        rep_id = ""
                                    saved = store.add_or_update(
                                        rule=str(item.get("rule") or ""),
                                        scope=str(item.get("scope") or "global"),
                                        tags=list(item.get("tags") or []),
                                        source=item_src,
                                        replace_id=rep_id,
                                    )
                                    if saved is not None:
                                        last_saved = saved
                                        plugin_self._emit_ws_event(
                                            b,
                                            "playbook.learned",
                                            {
                                                "id": saved.id,
                                                "scope": saved.scope,
                                                "label": scope_display_label(saved.scope),
                                                "rule": saved.rule,
                                                "source": saved.source,
                                                "count": len(store.entries),
                                            },
                                        )

                                if last_saved is not None:
                                    plugin_self._schedule_idle_consolidation(b, store, last_saved, ref_llm)

                            try:
                                bg_task = asyncio.get_running_loop().create_task(_bg_distill_and_settle())
                                plugin_self._track_bg_task(b, bg_task)
                            except RuntimeError:
                                pass
            finally:
                if b is not None:
                    b._playbook_active_goals = max(0, int(getattr(b, "_playbook_active_goals", 1)) - 1)
                _ = entered_main_goal

        runtime_mod.SkyDiveRuntime._run_goal = _patched_run_goal

    def on_bridge_init(self, bridge: Any) -> None:
        bridge.playbook_enabled = True
        bridge._playbook_store = None
        bridge._playbook_bg_tasks = set()
        bridge._playbook_consolidate_task = None
        bridge._playbook_active_goals = 0
        bridge._playbook_goal_seq = 0
        bridge.playbook_consolidate_debounce_s = CONSOLIDATE_IDLE_DEBOUNCE_SECONDS

    def on_bridge_stop(self, bridge: Any) -> None:
        self._cancel_pending_consolidation(bridge)
        bg_tasks = getattr(bridge, "_playbook_bg_tasks", None)
        if isinstance(bg_tasks, set):
            for task in list(bg_tasks):
                if not task.done():
                    task.cancel()
            bg_tasks.clear()

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        if isinstance(pf_cfg.get("playbook_enabled"), bool):
            bridge.playbook_enabled = bool(pf_cfg["playbook_enabled"])

    def export_config(self, bridge: Any) -> dict[str, Any]:
        store = self._get_store(bridge)
        store.ensure_loaded()
        return {
            "playbook_enabled": bool(getattr(bridge, "playbook_enabled", True)),
            "playbook_count": len(store.entries),
        }

    async def on_client_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        raw_text: str,
    ) -> bool:
        if etype == "playbook.undo":
            entry_id = str(data.get("id") or "").strip()
            store = self._get_store(bridge)
            removed = store.remove_by_id(entry_id)
            self._emit_ws_event(
                bridge,
                "playbook.updated",
                {"count": len(store.entries), "undone_id": entry_id, "removed": int(removed), "cleared": False},
            )
            return True

        if etype == "playbook.clear":
            store = self._get_store(bridge)
            removed = store.clear()
            self._emit_ws_event(
                bridge,
                "playbook.updated",
                {"count": 0, "removed": removed, "cleared": True},
            )
            return True

        return False

    def enrich_memory_turn(
        self,
        text: str,
        frame: Any,
        extra_frames: list[Any] | None,
        bridge: Any,
    ) -> str:
        if not text or "[Playbook Hints]" in text:
            return text
        if "[MODE: FAST_ACTION]" not in text and "[MODE: LOW_THINK_REFLECT]" not in text:
            return text
        if bridge is not None and not getattr(bridge, "playbook_enabled", True):
            return text

        memory, is_commit = get_enrich_memory_context()
        wst = _get_window_state(memory)
        frame_seq = getattr(frame, "seq", None) if frame is not None else None
        key = (text, frame_seq)

        # Preserve 100% byte-identical KV-cache prefix between `messages_with_ephemeral_user` and `append_user`.
        if is_commit and wst.pending_ephemeral_key == key and wst.pending_ephemeral_output is not None:
            out = wst.pending_ephemeral_output
            used_ids = set(wst.pending_ephemeral_ids)
            used_snaps = dict(wst.pending_ephemeral_snapshots)
            wst.injected_ids.update(used_ids)
            tctx = _ACTIVE_TASK_CTX.get()
            if tctx is not None:
                tctx.task_injected_ids.update(used_ids)
                tctx.task_injected_snapshots.update(used_snaps)
            wst.pending_ephemeral_key = None
            wst.pending_ephemeral_output = None
            wst.pending_ephemeral_ids.clear()
            wst.pending_ephemeral_snapshots.clear()
            return out

        backend = (
            getattr(bridge, "os_backend", None)
            if (bridge is not None and getattr(bridge, "os_backend", None) is not None)
            else get_host_os_backend()
        )
        store = self._get_store(bridge)
        snap = backend.query_desktop_state()
        tctx = _ACTIVE_TASK_CTX.get()
        goal_text = (tctx.goal_text if (tctx is not None and tctx.goal_text) else _extract_goal_from_turn_text(text))

        all_hits = store.retrieve_relevant(
            goal_text=goal_text,
            snap=snap,
            os_backend=backend,
            exclude_ids=None,
            top_k=MAX_INJECTED_PER_TURN + 4,
        )
        already_in_window = [e for e in all_hits if e.id in wst.injected_ids]
        hits = store.retrieve_relevant(
            goal_text=goal_text,
            snap=snap,
            os_backend=backend,
            exclude_ids=wst.injected_ids,
        )
        note = format_playbook_note(hits)
        out = (text + ("" if text.endswith("\n") else "\n") + note) if note else text
        hit_ids = {e.id for e in hits}
        tracked_ids = hit_ids | {e.id for e in already_in_window}
        tracked_snaps = {e.id: (e.scope, e.source, e.rule) for e in [*already_in_window, *hits]}

        if is_commit:
            wst.injected_ids.update(hit_ids)
            if tctx is not None:
                tctx.task_injected_ids.update(tracked_ids)
                tctx.task_injected_snapshots.update(tracked_snaps)
            wst.pending_ephemeral_key = None
            wst.pending_ephemeral_output = None
            wst.pending_ephemeral_ids.clear()
            wst.pending_ephemeral_snapshots.clear()
        else:
            wst.pending_ephemeral_key = key
            wst.pending_ephemeral_output = out
            wst.pending_ephemeral_ids = tracked_ids
            wst.pending_ephemeral_snapshots = tracked_snaps
        return out
