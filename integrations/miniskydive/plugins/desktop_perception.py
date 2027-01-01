"""Plugin: Cross-platform OS desktop perception with Delta-only memory injection (`DesktopPerceptionPlugin`).

Strictly OS-agnostic (`docs/miniskydive-upstream-sync.md` §一.2): reads `DesktopStateSnapshot`
exclusively via `HostOSBackend.query_desktop_state()` and enforces zero-bloat context hygiene:
  1. Emits one full `[OS Desktop State]` baseline on Step 1 of a new task (or after memory
     reset/compaction or display switch).
  2. Emits **0 characters (0 Tokens)** on subsequent Fast & Slow-Reflect turns when OS state
     is unchanged (surfacing only a tiny `[OS: cursor=busy]` tag during transient OS busy waits).
  3. Emits compact single-line `[OS Δ] ...` diffs ONLY for fields that actually changed,
     ignoring pure background Z-order permutations and foreground<->background window swaps.
  4. Places OS state lines at the tail of `turn.text` so upstream `_compact_turn_snippet()`
     preserves Goal, Step, and Executed Actions within its 160-character summary window.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Any

from os_backend import DesktopStateSnapshot, HostOSBackend, get_host_os_backend

from . import BridgePlugin, get_enrich_memory_context

_MINIMIZED_SUFFIX = " [minimized]"


def _format_foreground_desc(snap: DesktopStateSnapshot, *, include_rect: bool = True) -> str:
    t = (snap.window_title or "").strip()
    if len(t) > 56:
        t = t[:53] + "..."
    if t and snap.process_name:
        win_desc = f'"{t}" ({snap.process_name})'
    elif t:
        win_desc = f'"{t}"'
    elif snap.process_name:
        win_desc = f"({snap.process_name})"
    else:
        return ""
    if include_rect and snap.window_rect is not None:
        lx, ly, lw, lh = snap.window_rect
        win_desc += f" rect=[{lx}, {ly}, {lw}x{lh}]"
    if snap.is_elevated is True:
        win_desc += " [Elevated]"
    return win_desc


def _strip_minimized_tag(label: str) -> str:
    s = label.strip()
    return s[: -len(_MINIMIZED_SUFFIX)] if s.endswith(_MINIMIZED_SUFFIX) else s


def _foreground_as_bg_identity(snap: DesktopStateSnapshot) -> str:
    """Build the normalized `open_windows` label matching `snap`'s foreground window."""
    t = (snap.window_title or "").strip()
    if not t:
        return ""
    short_t = t if len(t) <= 44 else (t[:41] + "...")
    tag = f'"{short_t}"'
    if snap.process_name:
        tag += f" ({snap.process_name})"
    return tag


def _rect_significantly_changed(
    prev_rect: tuple[int, int, int, int] | None,
    cur_rect: tuple[int, int, int, int] | None,
    *,
    tol_px: int = 4,
) -> bool:
    if prev_rect == cur_rect:
        return False
    if prev_rect is None or cur_rect is None:
        return cur_rect is not None
    return any(abs(int(a) - int(b)) >= tol_px for a, b in zip(prev_rect, cur_rect))


def format_desktop_perception_block(snap: DesktopStateSnapshot) -> str:
    """Format a tri-state `DesktopStateSnapshot` into a compact Step-1 baseline block (or `""` if empty)."""
    fg_parts: list[str] = []

    win_desc = _format_foreground_desc(snap, include_rect=True)
    if win_desc:
        fg_parts.append(f"Foreground: {win_desc}")

    # Tri-state focus: omit completely when `None` so custom-rendered UIs are never mislabeled unfocused.
    if snap.has_text_caret is True:
        fg_parts.append("Focus: text-caret=active")
    elif snap.has_text_caret is False:
        fg_parts.append("Focus: none (click an input field before typing/pasting)")

    # Tri-state IME: omit when `"unknown"`.
    if snap.ime_mode == "cjk":
        fg_parts.append("IME: CJK")
    elif snap.ime_mode == "en":
        fg_parts.append("IME: EN")

    if snap.cursor_busy is True:
        fg_parts.append("Cursor: busy/loading")

    lines: list[str] = []
    if fg_parts:
        lines.append("- " + " | ".join(fg_parts))
    if snap.open_windows:
        lines.append("- Background windows: " + "; ".join(snap.open_windows[:6]))

    if not lines:
        return ""
    return "[OS Desktop State]\n" + "\n".join(lines)


def format_desktop_perception_delta(
    prev_snap: DesktopStateSnapshot,
    cur_snap: DesktopStateSnapshot,
) -> str:
    """Format only changed OS fields (`[OS Δ] ...`), `[OS: cursor=busy]`, or `""` (0 Tokens) if unchanged."""
    deltas: list[str] = []

    prev_fg_id = (
        (prev_snap.window_title or "").strip(),
        (prev_snap.process_name or "").strip().lower(),
        prev_snap.is_elevated,
    )
    cur_fg_id = (
        (cur_snap.window_title or "").strip(),
        (cur_snap.process_name or "").strip().lower(),
        cur_snap.is_elevated,
    )
    if cur_fg_id != prev_fg_id:
        win_desc = _format_foreground_desc(cur_snap, include_rect=True)
        deltas.append(f"Foreground -> {win_desc or 'none'}")
    elif _rect_significantly_changed(prev_snap.window_rect, cur_snap.window_rect) and cur_snap.window_rect is not None:
        lx, ly, lw, lh = cur_snap.window_rect
        deltas.append(f"WindowRect -> [{lx}, {ly}, {lw}x{lh}]")

    if cur_snap.has_text_caret != prev_snap.has_text_caret:
        if cur_snap.has_text_caret is True:
            deltas.append("Focus -> text-caret=active")
        elif cur_snap.has_text_caret is False:
            deltas.append("Focus -> none")
    elif (
        cur_snap.has_text_caret is True
        and cur_snap.focus_id != prev_snap.focus_id
        and cur_snap.focus_id is not None
    ):
        deltas.append("Focus -> text-caret=active (new control)")

    if cur_snap.ime_mode != prev_snap.ime_mode and cur_snap.ime_mode in ("cjk", "en"):
        deltas.append(f"IME -> {cur_snap.ime_mode.upper()}")

    abnormal_tags: list[str] = []
    if cur_snap.cursor_busy is True:
        if prev_snap.cursor_busy is not True:
            deltas.append("Cursor -> busy/loading")
        else:
            abnormal_tags.append("cursor=busy")
    elif prev_snap.cursor_busy is True and cur_snap.cursor_busy is False:
        deltas.append("Cursor -> ready")

    # Background window set diff (ignores Z-order shuffles and foreground <-> background swaps).
    prev_fg_tag = _foreground_as_bg_identity(prev_snap)
    cur_fg_tag = _foreground_as_bg_identity(cur_snap)
    prev_known_pool = {_strip_minimized_tag(w) for w in prev_snap.open_windows}
    if prev_fg_tag:
        prev_known_pool.add(prev_fg_tag)
    cur_bg_norm = {_strip_minimized_tag(w) for w in cur_snap.open_windows}

    added_bg = [w for w in cur_snap.open_windows[:6] if _strip_minimized_tag(w) not in prev_known_pool]
    closed_bg = [
        _strip_minimized_tag(w)
        for w in prev_snap.open_windows[:6]
        if _strip_minimized_tag(w) not in cur_bg_norm and _strip_minimized_tag(w) != cur_fg_tag
    ]
    if added_bg:
        deltas.append("Bg+: " + "; ".join(added_bg[:3]))
    if closed_bg:
        deltas.append("Bg-: " + "; ".join(closed_bg[:3]))

    if deltas:
        return "[OS Δ] " + " | ".join(deltas)
    if abnormal_tags:
        return "[OS: " + ", ".join(abnormal_tags) + "]"
    return ""


@dataclass
class DesktopPerceptionTracker:
    """Tracks last committed `DesktopStateSnapshot` per memory window for KV-cache-safe delta emission."""

    last_snap: DesktopStateSnapshot | None = None
    last_display_id: str = ""
    last_eviction_events: int = 0
    ephemeral_cache: tuple[str, str, str, DesktopStateSnapshot, str] | None = None

    def reset(self, *, eviction_events: int = 0) -> None:
        self.last_snap = None
        self.last_display_id = ""
        self.last_eviction_events = eviction_events
        self.ephemeral_cache = None


def _get_or_bind_memory_tracker(memory: Any) -> DesktopPerceptionTracker | None:
    if memory is None:
        return None
    tracker: DesktopPerceptionTracker | None = getattr(memory, "_pf_os_perception_tracker", None)
    evictions = int(getattr(memory, "_eviction_events", 0) or 0)
    turns = getattr(memory, "_turns", None)
    if tracker is None:
        tracker = DesktopPerceptionTracker(last_eviction_events=evictions)
        setattr(memory, "_pf_os_perception_tracker", tracker)
        return tracker
    if (isinstance(turns, list) and len(turns) == 0 and tracker.last_snap is not None) or (
        evictions != tracker.last_eviction_events
    ):
        tracker.reset(eviction_events=evictions)
    return tracker


def _is_fresh_task_baseline_turn(text: str) -> bool:
    return (
        "[MODE: FAST_ACTION]" in text
        and "New user request (" in text
        and "[PERSISTENT GOAL CONTINUATION" not in text
    )


def _frame_identity(frame: Any, extra_frames: list[Any] | None) -> tuple[str, str]:
    target = extra_frames[-1] if extra_frames else frame
    if target is None:
        return "", ""
    seq = str(getattr(target, "seq", "") or "")
    disp = str(getattr(target, "display_id", "") or "")
    return seq, disp


def inject_desktop_perception(
    text: str,
    frame: Any,
    extra_frames: list[Any] | None,
    *,
    os_backend: HostOSBackend | None = None,
    tracker: DesktopPerceptionTracker | None = None,
    commit: bool = True,
) -> str:
    """Append baseline `[OS Desktop State]` or `[OS Δ]` at the tail of screenshot-bearing turns."""
    if not text or "[OS Desktop State]" in text or "[OS Δ]" in text or "[OS: " in text:
        return text
    if frame is None and not extra_frames:
        return text
    if "[MODE: FAST_ACTION]" not in text and "[MODE: LOW_THINK_REFLECT]" not in text:
        return text
    if "Trigger: proactive_screen_change" in text:
        return text

    frame_seq, display_id = _frame_identity(frame, extra_frames)

    # Exact byte-for-byte replay when an ephemeral `early_partial` turn is subsequently committed.
    if commit and tracker is not None and tracker.ephemeral_cache is not None:
        c_raw, c_seq, c_out, c_snap, c_disp = tracker.ephemeral_cache
        tracker.ephemeral_cache = None
        if c_raw == text and c_seq == frame_seq:
            tracker.last_snap = c_snap
            if c_disp:
                tracker.last_display_id = c_disp
            return c_out

    backend = os_backend or get_host_os_backend()
    snap = backend.query_desktop_state()

    display_switched = bool(
        tracker is not None
        and display_id
        and tracker.last_display_id
        and display_id != tracker.last_display_id
    )
    need_full_baseline = (
        tracker is None
        or tracker.last_snap is None
        or display_switched
        or _is_fresh_task_baseline_turn(text)
    )

    if need_full_baseline:
        block = format_desktop_perception_block(snap)
    else:
        assert tracker is not None and tracker.last_snap is not None
        block = format_desktop_perception_delta(tracker.last_snap, snap)

    out = text if not block else (text + ("" if text.endswith("\n") else "\n") + block + "\n")

    if tracker is not None:
        has_any_os_truth = bool(
            snap.window_title
            or snap.process_name
            or snap.open_windows
            or snap.has_text_caret is not None
            or snap.ime_mode != "unknown"
            or snap.cursor_busy is not None
        )
        if commit:
            tracker.ephemeral_cache = None
            if has_any_os_truth:
                tracker.last_snap = snap
                if display_id:
                    tracker.last_display_id = display_id
        elif has_any_os_truth:
            tracker.ephemeral_cache = (text, frame_seq, out, snap, display_id)

    return out


class DesktopPerceptionPlugin(BridgePlugin):
    """Injects sub-millisecond OS window/focus/IME baseline & deltas into screenshot turns."""

    name = "desktop_perception"

    def enrich_memory_turn(
        self,
        text: str,
        frame: Any,
        extra_frames: list[Any] | None,
        bridge: Any,
    ) -> str:
        if bridge is not None and not getattr(bridge, "desktop_perception_enabled", True):
            return text
        backend = getattr(bridge, "os_backend", None) if bridge is not None else None
        memory, commit = get_enrich_memory_context()
        tracker = _get_or_bind_memory_tracker(memory)
        return inject_desktop_perception(
            text,
            frame,
            extra_frames,
            os_backend=backend,
            tracker=tracker,
            commit=commit,
        )

