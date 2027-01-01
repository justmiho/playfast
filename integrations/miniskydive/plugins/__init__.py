"""Modular external plugin architecture for Playfast's MiniSkydive bridge.

All Playfast intelligence and capability extensions live here as self-contained,
fault-isolated plugins without modifying any file inside `third_party/miniskydive`.
"""
from __future__ import annotations

import contextvars
import sys
from typing import Any

_ENRICH_MEMORY_CTX: contextvars.ContextVar[tuple[Any, bool]] = contextvars.ContextVar(
    "_pf_enrich_memory_ctx",
    default=(None, True),
)
_GLOBAL_MEMORY_HOOK_INSTALLED = False


def get_enrich_memory_context() -> tuple[Any, bool]:
    """Return `(memory_instance, is_commit)` during `PluginManager.enrich_memory_turn`."""
    return _ENRICH_MEMORY_CTX.get()


class BridgePlugin:
    """Base interface for external MiniSkydive extensions."""

    name: str = "base"
    wire_verbs: frozenset[str] = frozenset()

    def install_upstream_hooks(self, manager: "PluginManager") -> None:
        """Install one-time in-memory hooks onto upstream `skydive_agent` modules."""

    def on_bridge_init(self, bridge: Any) -> None:
        """Initialize per-bridge-instance state."""

    def on_bridge_session_ready(self, bridge: Any, session: Any) -> None:
        """Called once `SkydiveAppSession` and `create_app` are instantiated."""

    def on_bridge_stop(self, bridge: Any) -> None:
        """Clean up timers or per-session resources on disconnect."""

    def on_apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        """Apply fields from `POST /v1/config` -> `body['playfast']`."""

    def export_config(self, bridge: Any) -> dict[str, Any]:
        """Return fields to expose in `/v1/config` -> `resp['playfast']`."""
        return {}

    def enrich_memory_turn(
        self,
        text: str,
        frame: Any,
        extra_frames: list[Any] | None,
        bridge: Any,
    ) -> str:
        """Append-only enrichment for user memory turns (100% KV-cache prefix safe)."""
        return text

    async def on_client_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        raw_text: str,
    ) -> bool:
        """Inspect or handle controller -> bridge WebSocket JSON events. Return True if consumed."""
        return False

    def on_server_ws_message(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        msg: dict[str, Any],
    ) -> bool:
        """Inspect or mutate upstream -> controller WebSocket JSON events. Return True if `msg` mutated."""
        return False

    async def on_wire_command(
        self,
        bridge: Any,
        cmd: Any,
        item: dict[str, Any],
    ) -> tuple[bool, bool, str | None]:
        """Handle custom `computer.commands` verbs. Returns `(handled, ok, error)`."""
        return False, False, None

    def on_after_pointer_command(self, bridge: Any, verb: str, ok: bool) -> None:
        """Hook invoked after a pointer command (`click`, `drag`, `mouse_up`, etc.) completes."""

    def should_stream_screen(self, bridge: Any) -> bool:
        """Return True if this plugin requires continuous screen change streaming."""
        return False


class PluginManager:
    """Manages plugin registration, fault-isolated hook installation, and event dispatch."""

    def __init__(self) -> None:
        self._plugins: list[BridgePlugin] = []
        self._by_name: dict[str, BridgePlugin] = {}
        self.installed: set[str] = set()
        self.degraded: dict[str, str] = {}
        self._memory_hook_installed = False
        self.active_bridge: Any = None

    @property
    def plugins(self) -> list[BridgePlugin]:
        return list(self._plugins)

    def get(self, name: str) -> Any:
        return self._by_name.get(name)

    def register(self, plugin: BridgePlugin) -> BridgePlugin:
        if plugin.name in self._by_name:
            return self._by_name[plugin.name]
        self._plugins.append(plugin)
        self._by_name[plugin.name] = plugin
        return plugin

    def active_plugins(self) -> list[BridgePlugin]:
        return [p for p in self._plugins if p.name not in self.degraded]

    def wire_verbs(self) -> set[str]:
        out: set[str] = set()
        for p in self.active_plugins():
            out.update(p.wire_verbs)
        return out

    def _install_shared_memory_hook(self) -> None:
        global _GLOBAL_MEMORY_HOOK_INSTALLED
        if self._memory_hook_installed or _GLOBAL_MEMORY_HOOK_INSTALLED:
            self._memory_hook_installed = True
            return
        import skydive_agent.context.memory as memory_mod

        orig_append_user = memory_mod.SharedKVCacheMemory32K.append_user
        orig_ephemeral_user = memory_mod.SharedKVCacheMemory32K.messages_with_ephemeral_user
        mgr = self

        def _patched_append_user(
            self_mem: Any,
            text: str,
            *,
            frame: Any = None,
            extra_frames: list[Any] | None = None,
            tag: str = "",
            pinned: bool = False,
            ts: float | None = None,
        ) -> bool:
            enriched = mgr.enrich_memory_turn(
                text,
                frame,
                extra_frames,
                memory=self_mem,
                commit=True,
            )
            return orig_append_user(
                self_mem,
                enriched,
                frame=frame,
                extra_frames=extra_frames,
                tag=tag,
                pinned=pinned,
                ts=ts,
            )

        def _patched_ephemeral_user(
            self_mem: Any,
            text: str,
            *,
            frame: Any = None,
            extra_frames: list[Any] | None = None,
            ts: float | None = None,
        ) -> list[dict[str, Any]]:
            enriched = mgr.enrich_memory_turn(
                text,
                frame,
                extra_frames,
                memory=self_mem,
                commit=False,
            )
            return orig_ephemeral_user(
                self_mem,
                enriched,
                frame=frame,
                extra_frames=extra_frames,
                ts=ts,
            )

        memory_mod.SharedKVCacheMemory32K.append_user = _patched_append_user
        memory_mod.SharedKVCacheMemory32K.messages_with_ephemeral_user = _patched_ephemeral_user
        self._memory_hook_installed = True
        _GLOBAL_MEMORY_HOOK_INSTALLED = True

    def install_all_upstream_hooks(self) -> None:
        """Install shared memory hook and each plugin's upstream hooks with fault isolation."""
        try:
            self._install_shared_memory_hook()
        except Exception as exc:
            print(f"[PlayfastPlugin] WARNING: shared memory hook degraded: {exc}", file=sys.stderr, flush=True)

        for plugin in self._plugins:
            if plugin.name in self.installed or plugin.name in self.degraded:
                continue
            try:
                plugin.install_upstream_hooks(self)
                self.installed.add(plugin.name)
            except Exception as exc:
                self.degraded[plugin.name] = f"{type(exc).__name__}: {exc}"
                print(
                    f"[PlayfastPlugin] WARNING: plugin '{plugin.name}' degraded and was skipped: {exc}",
                    file=sys.stderr,
                    flush=True,
                )

    def enrich_memory_turn(
        self,
        text: str,
        frame: Any,
        extra_frames: list[Any] | None,
        *,
        memory: Any = None,
        commit: bool = True,
    ) -> str:
        out = text
        bridge = self.active_bridge
        tok = _ENRICH_MEMORY_CTX.set((memory, commit))
        try:
            for plugin in self.active_plugins():
                try:
                    out = plugin.enrich_memory_turn(out, frame, extra_frames, bridge)
                except Exception as exc:
                    print(
                        f"[PlayfastPlugin] WARNING: plugin '{plugin.name}' enrich_memory_turn error: {exc}",
                        file=sys.stderr,
                        flush=True,
                    )
        finally:
            _ENRICH_MEMORY_CTX.reset(tok)
        return out

    def init_bridge(self, bridge: Any) -> None:
        self.active_bridge = bridge
        for plugin in self.active_plugins():
            try:
                plugin.on_bridge_init(bridge)
            except Exception as exc:
                print(f"[PlayfastPlugin] WARNING: plugin '{plugin.name}' init error: {exc}", file=sys.stderr, flush=True)

    def notify_session_ready(self, bridge: Any, session: Any) -> None:
        for plugin in self.active_plugins():
            try:
                plugin.on_bridge_session_ready(bridge, session)
            except Exception as exc:
                print(
                    f"[PlayfastPlugin] WARNING: plugin '{plugin.name}' session_ready error: {exc}",
                    file=sys.stderr,
                    flush=True,
                )

    def stop_bridge(self, bridge: Any) -> None:
        for plugin in self.active_plugins():
            try:
                plugin.on_bridge_stop(bridge)
            except Exception:
                pass

    def apply_config(self, bridge: Any, pf_cfg: dict[str, Any]) -> None:
        ordered = sorted(self.active_plugins(), key=lambda p: 0 if p.name == "dual_brain" else 1)
        for plugin in ordered:
            try:
                plugin.on_apply_config(bridge, pf_cfg)
            except Exception as exc:
                print(
                    f"[PlayfastPlugin] WARNING: plugin '{plugin.name}' apply_config error: {exc}",
                    file=sys.stderr,
                    flush=True,
                )

    def export_config(self, bridge: Any) -> dict[str, Any]:
        merged: dict[str, Any] = {}
        for plugin in self.active_plugins():
            try:
                merged.update(plugin.export_config(bridge))
            except Exception:
                pass
        return merged

    async def dispatch_client_ws(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        raw_text: str,
    ) -> bool:
        for plugin in self.active_plugins():
            try:
                if await plugin.on_client_ws_message(bridge, etype, data, raw_text):
                    return True
            except Exception as exc:
                print(
                    f"[PlayfastPlugin] WARNING: plugin '{plugin.name}' client_ws error: {exc}",
                    file=sys.stderr,
                    flush=True,
                )
        return False

    def dispatch_server_ws(
        self,
        bridge: Any,
        etype: str,
        data: dict[str, Any],
        msg: dict[str, Any],
    ) -> bool:
        mutated = False
        for plugin in self.active_plugins():
            try:
                if plugin.on_server_ws_message(bridge, etype, data, msg):
                    mutated = True
            except Exception as exc:
                print(
                    f"[PlayfastPlugin] WARNING: plugin '{plugin.name}' server_ws error: {exc}",
                    file=sys.stderr,
                    flush=True,
                )
        return mutated

    async def dispatch_wire_command(
        self,
        bridge: Any,
        cmd: Any,
        item: dict[str, Any],
    ) -> tuple[bool, bool, str | None]:
        for plugin in self.active_plugins():
            try:
                handled, ok, err = await plugin.on_wire_command(bridge, cmd, item)
                if handled:
                    return True, ok, err
            except Exception as exc:
                return True, False, f"plugin_{plugin.name}_error: {exc}"
        return False, False, None

    def notify_after_pointer_command(self, bridge: Any, verb: str, ok: bool) -> None:
        for plugin in self.active_plugins():
            try:
                plugin.on_after_pointer_command(bridge, verb, ok)
            except Exception:
                pass

    def should_stream_screen(self, bridge: Any) -> bool:
        for plugin in self.active_plugins():
            try:
                if plugin.should_stream_screen(bridge):
                    return True
            except Exception:
                pass
        return False
