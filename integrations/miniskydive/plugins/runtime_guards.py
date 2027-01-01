"""Plugin: Runtime loop guards, step budget management, proxy env hygiene, DSML cleanup, and VAD/ASR memory guards.

Protects unmodified upstream `SkyDiveRuntime` against:
  1. Bracketed IPv6 `[::1]` entries in Windows `NO_PROXY` crashing `httpx` URL parsing.
  2. Inline DSML `string="true"` parameter attributes leaking into plain-text action lines.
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
