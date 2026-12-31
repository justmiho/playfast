"""End-to-end integration test for integrations/miniskydive/host_bridge.py against unmodified upstream."""
from __future__ import annotations

import json
from pathlib import Path
import struct
import subprocess
import sys

PIPE_HEADER = struct.Struct("!BI")
MSG_WS_JSON = 1
MSG_RPC_REQUEST = 3
MSG_RPC_RESPONSE = 4
MSG_HOST_DISPLAY_SYNC = 6


def send_frame(proc: subprocess.Popen[bytes], kind: int, obj: dict) -> None:
    assert proc.stdin is not None
    payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
    proc.stdin.write(PIPE_HEADER.pack(kind, len(payload)) + payload)
    proc.stdin.flush()


def recv_frame(proc: subprocess.Popen[bytes]) -> tuple[int, dict]:
    assert proc.stdout is not None
    hdr = proc.stdout.read(PIPE_HEADER.size)
    if len(hdr) != PIPE_HEADER.size:
        raise EOFError("Unexpected EOF reading pipe header")
    kind, length = PIPE_HEADER.unpack(hdr)
    body = proc.stdout.read(length) if length else b""
    if len(body) != length:
        raise EOFError("Unexpected EOF reading pipe body")
    return kind, json.loads(body.decode("utf-8"))


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    bridge = root / "integrations" / "miniskydive" / "host_bridge.py"
    upstream = root / "third_party" / "miniskydive" / "src"

    proc = subprocess.Popen(
        [sys.executable, "-u", str(bridge), "--upstream", str(upstream)],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    try:
        # 1. Upstream SkydiveAppSession emits session.created immediately.
        saw_created = False
        for _ in range(10):
            kind, msg = recv_frame(proc)
            if kind == MSG_WS_JSON and msg.get("type") == "session.created":
                saw_created = True
                break
        assert saw_created, "Did not receive session.created from upstream SkydiveAppSession"

        # 2. Initially no token is configured in memory.
        send_frame(proc, MSG_RPC_REQUEST, {"id": 1, "method": "GET", "path": "/v1/config"})
        while True:
            kind, msg = recv_frame(proc)
            if kind == MSG_RPC_RESPONSE and msg.get("id") == 1:
                assert msg["status"] == 200
                assert msg["body"]["has_token"] is False
                break

        # 3. Push URL, Model, and Key in memory via POST /v1/config RPC.
        send_frame(proc, MSG_RPC_REQUEST, {
            "id": 2,
            "method": "POST",
            "path": "/v1/config",
            "body": {
                "dialect": "deepseek",
                "url": "https://api.example.invalid/v1",
                "model": "test-vision-model",
                "token": "sk-memory-only-test-key",
                "virtual_cursor": True,
                "asr": {"mode": "local", "local_profile": "sensevoice-small"},
                "capture": {"max_edge": 1280, "jpeg_quality": 60},
            },
        })
        while True:
            kind, msg = recv_frame(proc)
            if kind == MSG_RPC_RESPONSE and msg.get("id") == 2:
                assert msg["status"] == 200
                body = msg["body"]
                assert body["url"] == "https://api.example.invalid/v1"
                assert body["model"] == "test-vision-model"
                assert body["has_token"] is True
                assert body["capture"]["max_edge"] == 1280
                assert body["capture"]["jpeg_quality"] == 60
                break

        # 4. Query host displays via upstream GET /v1/displays.
        send_frame(proc, MSG_RPC_REQUEST, {"id": 3, "method": "GET", "path": "/v1/displays"})
        while True:
            kind, msg = recv_frame(proc)
            if kind == MSG_RPC_RESPONSE and msg.get("id") == 3:
                assert msg["status"] == 200
                assert "displays" in msg["body"]
                break

        # 5. Live start / stop & display sync.
        send_frame(proc, MSG_HOST_DISPLAY_SYNC, {"device": r"\\.\DISPLAY1"})
        send_frame(proc, MSG_WS_JSON, {"type": "live.start", "data": {}})
        saw_live_on = False
        for _ in range(20):
            kind, msg = recv_frame(proc)
            if kind == MSG_WS_JSON and msg.get("type") == "live.state" and msg.get("data", {}).get("on") is True:
                saw_live_on = True
                break
        assert saw_live_on, "Did not receive live.state on=True"

        send_frame(proc, MSG_WS_JSON, {"type": "live.stop", "data": {}})
        saw_live_off = False
        for _ in range(20):
            kind, msg = recv_frame(proc)
            if kind == MSG_WS_JSON and msg.get("type") == "live.state" and msg.get("data", {}).get("on") is False:
                saw_live_off = True
                break
        assert saw_live_off, "Did not receive live.state on=False"

        # 6. Close stdin -> clean exit (in-memory secrets wiped).
        assert proc.stdin is not None
        proc.stdin.close()
        rc = proc.wait(timeout=10)
        assert rc == 0, f"host_bridge exited with {rc}"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)

    # 7. Verify --host-input-proxy boots cleanly, encodes binary SendInput frames, and rewrites UIPI guidance.
    sys.path.insert(0, str(bridge.parent))
    import host_bridge as hb

    rewritten = hb._rewrite_playfast_uipi_error(
        "Windows UIPI blocked: target window 'wegame.exe' runs at High/Admin, "
        "higher than MiniSkydive (Medium, UIAccess=0). "
        "Please take over this step manually or click 'Restart as Admin' in Settings."
    )
    assert "Restart as Admin" not in rewritten
    assert "PlayfastService" in rewritten

    sent_frames: list[tuple[int, bytes]] = []

    class _FakeWriter:
        def send(self, kind: int, payload: bytes) -> None:
            sent_frames.append((kind, payload))
            req_id, count = hb.HOST_INPUT_HEADER.unpack_from(payload, 0)
            assert count == 2
            proxy.on_result(hb.HOST_INPUT_RESULT.pack(req_id, count, 0))

    proxy = hb.HostInputProxy(_FakeWriter())  # type: ignore[arg-type]

    class _FakeMI:
        dx = -42
        dy = 32768
        mouseData = 0xFFFFFF88
        dwFlags = 0x8001

    class _FakeKI:
        wVk = 0
        wScan = 0x4E2D
        dwFlags = 0x0004

    class _FakeUnion:
        mi = _FakeMI()
        ki = _FakeKI()

    class _FakeItem:
        def __init__(self, t: int) -> None:
            self.type = t
            self.u = _FakeUnion()

    proxy.send_inputs([_FakeItem(0), _FakeItem(1)])
    assert len(sent_frames) == 1
    f_kind, f_body = sent_frames[0]
    assert f_kind == hb.MSG_HOST_INPUT_INJECT
    req_id, count = hb.HOST_INPUT_HEADER.unpack_from(f_body, 0)
    assert req_id == 1 and count == 2
    it0 = hb.HOST_INPUT_ITEM.unpack_from(f_body, hb.HOST_INPUT_HEADER.size)
    it1 = hb.HOST_INPUT_ITEM.unpack_from(f_body, hb.HOST_INPUT_HEADER.size + hb.HOST_INPUT_ITEM.size)
    assert it0 == (0, 0x8001, -42, 32768, 0xFFFFFF88)
    assert it1 == (1, 0x0004, 0, 0x4E2D, 0)

    proc_proxy = subprocess.Popen(
        [sys.executable, "-u", str(bridge), "--upstream", str(upstream), "--host-input-proxy"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    try:
        saw_created = False
        for _ in range(10):
            kind, msg = recv_frame(proc_proxy)
            if kind == MSG_WS_JSON and msg.get("type") == "session.created":
                saw_created = True
                break
        assert saw_created, "host_bridge --host-input-proxy did not emit session.created"
        assert proc_proxy.stdin is not None
        proc_proxy.stdin.close()
        rc = proc_proxy.wait(timeout=10)
        assert rc == 0, f"host_bridge --host-input-proxy exited with {rc}"
    finally:
        if proc_proxy.poll() is None:
            proc_proxy.kill()
            proc_proxy.wait(timeout=5)

    # 8. Verify 1:1 ROI zoom, local coordinate clicking, overlay/crosshair remapping, and auto full-screen restore.
    sys.path.insert(0, str(upstream))
    hb._install_upstream_roi_hooks()

    import asyncio
    import tempfile
    from typing import Any, AsyncIterator
    from PIL import Image
    import skydive_agent.actions.windows_executor as win_exec_mod
    from skydive_agent.actions.parser import LineActionParser, parse_action_line
    from skydive_agent.actions.windows_executor import WindowsExecutor, WindowsScreenImage, map_windows_coords
    from skydive_agent.agent.prompts import build_system_prompt
    from skydive_agent.api.server import create_app
    from skydive_agent.api.skydive_session import SkydiveAppSession
    from skydive_agent.config import AppConfig
    from skydive_agent.llm.client import LLMCallResult

    # 8a. System prompt & parser variations.
    win_prompt = build_system_prompt("windows", coord_space="pixel")
    assert "zoom X1 Y1 X2 Y2" in win_prompt
    assert "zoom_out" in win_prompt
    assert "Close-Up Inspection & Local Clicking" in win_prompt

    c_box = parse_action_line("zoom (920, 450) -> (380, 150)")
    assert c_box is not None and c_box.verb == "zoom"
    assert c_box.args == {"x1": 380, "y1": 150, "x2": 920, "y2": 450}
    c_pt = parse_action_line("zoom 650 270")
    assert c_pt is not None and c_pt.verb == "zoom" and c_pt.args == {"x": 650, "y": 270}
    c_out1 = parse_action_line("zoom_out")
    c_out2 = parse_action_line("zoom reset")
    assert c_out1 is not None and c_out1.verb == "zoom_out"
    assert c_out2 is not None and c_out2.verb == "zoom_out"

    stream_parser = LineActionParser()
    dsml_cmds = stream_parser.feed(
        '<|DSML|function_calls><|DSML|invoke name="zoom">'
        '<|DSML|parameter name="x1">380</|DSML|parameter>'
        '<|DSML|parameter name="y1">150</|DSML|parameter>'
        '<|DSML|parameter name="x2">920</|DSML|parameter>'
        '<|DSML|parameter name="y2">450</|DSML|parameter>'
        "</|DSML|invoke></|DSML|function_calls>\n"
    )
    assert len(dsml_cmds) == 1 and dsml_cmds[0].verb == "zoom"
    assert dsml_cmds[0].args == {"x1": 380, "y1": 150, "x2": 920, "y2": 450}

    # 8b. Full closed-loop simulation on a 2560x1080 ultrawide desktop with a tiny target at physical (1100, 390).
    phys_w, phys_h = 2560, 1080
    target_phys = (1100, 390)
    synth_rgb = Image.new("RGB", (phys_w, phys_h), (28, 32, 44))
    for dx in range(-3, 4):
        for dy in range(-3, 4):
            synth_rgb.putpixel((target_phys[0] + dx, target_phys[1] + dy), (250, 210, 40))

    def _fake_capture_windows_image(*, max_edge: int = 1280, display_target: str = "auto") -> WindowsScreenImage:
        im = synth_rgb.copy()
        longest = max(im.width, im.height)
        if max_edge > 0 and longest > max_edge:
            scale = max_edge / float(longest)
            im = im.resize(
                (max(2, int(round(im.width * scale))), max(2, int(round(im.height * scale)))),
                Image.Resampling.BILINEAR,
            )
        return WindowsScreenImage(im, (0, 0, phys_w, phys_h), "1")

    def _fake_resolve_windows_display(display_target: str = "auto") -> dict[str, Any]:
        return {
            "id": "1",
            "index": 1,
            "device": r"\\.\DISPLAY1",
            "left": 0,
            "top": 0,
            "width": phys_w,
            "height": phys_h,
            "primary": True,
            "active": True,
        }

    orig_cap_img = win_exec_mod.capture_windows_image
    orig_res_disp = win_exec_mod.resolve_windows_display
    win_exec_mod.capture_windows_image = _fake_capture_windows_image
    win_exec_mod.resolve_windows_display = _fake_resolve_windows_display

    clicked_physical: list[tuple[int, int, tuple[int, int, int, int] | None]] = []
    ui_events: list[dict[str, Any]] = []

    class _CapturingUIWriter:
        def send(self, kind: int, payload: bytes) -> None:
            if kind == hb.MSG_WS_JSON:
                ui_events.append(json.loads(payload.decode("utf-8")))

        def send_json(self, kind: int, obj: Any) -> None:
            if kind == hb.MSG_WS_JSON:
                ui_events.append(obj)

    class _RecordingWindowsExecutor(WindowsExecutor):
        async def execute(self, cmd: Any, frame: Any = None) -> Any:
            from skydive_agent.types import ActionResult

            if cmd.verb in ("click", "double_click", "right_click", "move", "mouse_down", "mouse_up"):
                pbounds = self._resolve_target_bounds(frame)
                px, py = map_windows_coords(
                    cmd.args["x"], cmd.args["y"], frame=frame, primary_bounds=pbounds, coord_space=self.coord_space
                )
                clicked_physical.append((px, py, getattr(frame, "display_bounds", None)))
            return ActionResult(command=cmd, ok=True, elapsed_ms=1.0, simulated=True)

    class _FakeZoomClickLLM:
        def __init__(self) -> None:
            self.fast_calls = 0
            self.fast_prompts: list[str] = []
            self.last_usage: dict[str, int] = {"prompt_tokens": 200, "completion_tokens": 12}
            self.last_ttft_ms: float = 12.0

        def for_session(self, session_id: str) -> "_FakeZoomClickLLM":
            return self

        async def aclose(self) -> None:
            return

        @staticmethod
        def _extract_last_user_text(messages: list[dict[str, Any]]) -> str:
            content = messages[-1]["content"]
            if isinstance(content, str):
                return content
            return "\n".join(p.get("text", "") for p in content if isinstance(p, dict) and p.get("type") == "text")

        async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
            self.fast_calls += 1
            prompt_txt = self._extract_last_user_text(messages)
            self.fast_prompts.append(prompt_txt)
            if self.fast_calls == 1:
                # Overview is 1280x540 -> request close-up around WeGame server panel.
                assert "Screenshot resolution: 1280x540 pixels" in prompt_txt
                assert "Zoomed 1:1 ROI active" not in prompt_txt
                yield "zoom 380 150 920 450\n"
            elif self.fast_calls == 2:
                # Close-up 1:1 ROI frame -> click target_phys using local cropped coordinates!
                assert "Zoomed 1:1 ROI active" in prompt_txt
                m = hb.re.search(r"desktop region \[(\d+), (\d+), (\d+)x(\d+)\] of 2560x1080", prompt_txt)
                assert m is not None, f"Missing ROI region metadata in prompt: {prompt_txt}"
                crop_x, crop_y, crop_w, crop_h = (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)))
                assert f"Screenshot resolution: {crop_w}x{crop_h} pixels" in prompt_txt
                local_x = target_phys[0] - crop_x
                local_y = target_phys[1] - crop_y
                assert 0 <= local_x < crop_w and 0 <= local_y < crop_h
                yield f"click {local_x} {local_y}\n"
            else:
                # Auto-restored full-screen 1280x540 confirmation frame with remapped crosshair!
                assert "Screenshot resolution: 1280x540 pixels" in prompt_txt
                assert "Zoomed 1:1 ROI active" not in prompt_txt
                assert "red crosshair marks exact landing point 550, 195" in prompt_txt, prompt_txt
                yield 'say "已精准点击班德尔城"\ndone "clicked"\n'

        async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
            return LLMCallResult(
                content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                reasoning_content="",
                ttft_ms=10.0,
                elapsed_ms=20.0,
                usage={"prompt_tokens": 250, "completion_tokens": 20},
            )

    async def _run_roi_closed_loop_test() -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            cfg = AppConfig()
            cfg.agent.device_target = "windows"
            cfg.agent.dry_run = False
            cfg.agent.coord_space = "pixel"
            cfg.agent.watch_max_edge = 1280
            cfg.agent.jpeg_quality = 58
            cfg.agent.post_action_settle_ms = 0
            cfg.agent.virtual_cursor = True
            cfg.context.runs_dir = tmpdir
            cfg.context.persistent_desktop_memory = False
            cfg.context.restore_recent_memory = False

            fake_llm = _FakeZoomClickLLM()
            ui_writer = _CapturingUIWriter()
            b_inst = hb.HostBridge(upstream, ui_writer)  # type: ignore[arg-type]
            b_inst.max_edge = 1280
            b_inst.jpeg_quality = 58
            b_inst.app = create_app(cfg)
            # Inject fake LLM into base runtime before creating SkydiveAppSession.
            b_inst.app.state.runtime.llm = fake_llm
            b_inst.app.state.runtime.reflector.llm = fake_llm
            b_inst.executor = _RecordingWindowsExecutor(coord_space="pixel", display_target="auto")
            b_inst.ws = hb.BridgeWebSocket(b_inst._on_server_text)
            b_inst.session = SkydiveAppSession(b_inst.ws, b_inst.app.state.runtime)
            b_inst.bind_session_local_executor(b_inst.session)
            b_inst.session.runtime.llm = fake_llm
            b_inst.session.runtime.reflector.llm = fake_llm

            sess_task = asyncio.create_task(b_inst.session.run())
            try:
                await b_inst.ws.push_text(json.dumps({
                    "type": "session.create",
                    "id": "roi_test_hello",
                    "ts": 0.0,
                    "data": {
                        "mode": "drive",
                        "modes": ["drive", "dry-run"],
                        "live": False,
                        "capabilities": ["fresh_frame", "virtual_cursor"],
                        "displays": [{"id": 1, "width_pt": phys_w, "height_pt": phys_h, "scale": 1.0, "origin": [0, 0]}],
                    },
                }))
                await asyncio.sleep(0.05)
                await b_inst.upload_fresh_baseline()
                await asyncio.sleep(0.05)

                await b_inst.ws.push_text(json.dumps({
                    "type": "input.text.append",
                    "data": {"text": "放大看清并点击班德尔城"},
                }))

                for _ in range(100):
                    if any(e.get("type") == "task.outcome" for e in ui_events):
                        break
                    await asyncio.sleep(0.03)

                assert fake_llm.fast_calls == 3, f"Expected 3 fast steps (zoom -> click -> done), got {fake_llm.fast_calls}"
                assert len(clicked_physical) == 1, f"Expected 1 physical click, got {clicked_physical}"
                px, py, used_bounds = clicked_physical[0]
                assert (px, py) == target_phys, f"Expected exact physical click {target_phys}, got {(px, py)}"
                assert used_bounds is not None and used_bounds != (0, 0, phys_w, phys_h)
                assert b_inst.active_roi is None, "active_roi should auto-reset to None after click"

                # Verify both cursor.move(click) and touch.ripple(click) were remapped to full-monitor normalized coords!
                exp_nx = round(target_phys[0] / float(phys_w), 4)
                exp_ny = round(target_phys[1] / float(phys_h), 4)
                click_cursors = [
                    e["data"] for e in ui_events
                    if e.get("type") == "cursor.move" and e.get("data", {}).get("verb") == "click"
                ]
                ripples = [e["data"] for e in ui_events if e.get("type") == "touch.ripple"]
                assert click_cursors, "Missing cursor.move for click"
                assert ripples, "Missing touch.ripple for click"
                assert abs(click_cursors[-1]["nx"] - exp_nx) <= 0.002 and abs(click_cursors[-1]["ny"] - exp_ny) <= 0.002, (
                    f"cursor.move not remapped to full monitor: {click_cursors[-1]} vs ({exp_nx}, {exp_ny})"
                )
                assert abs(ripples[-1]["nx"] - exp_nx) <= 0.002 and abs(ripples[-1]["ny"] - exp_ny) <= 0.002, (
                    f"touch.ripple not remapped to full monitor: {ripples[-1]} vs ({exp_nx}, {exp_ny})"
                )

                # Also verify manual `zoom` -> `zoom_out` command handling and `_local_executor` (`mouse_down` / `mouse_up`) routing.
                await b_inst._handle_commands([{"cmd_id": "z1", "line": "zoom 640 270", "target": {"x": 640, "y": 270}}])
                assert b_inst.active_roi is not None
                await b_inst.upload_fresh_baseline()
                await asyncio.sleep(0.03)
                roi_fr = b_inst.latest_frame
                assert roi_fr is not None and roi_fr.display_bounds != (0, 0, phys_w, phys_h)
                rx0, ry0, rw0, rh0 = roi_fr.display_bounds
                md_cmd = parse_action_line(f"mouse_down {rw0 // 2} {rh0 // 2}")
                mu_cmd = parse_action_line(f"mouse_up {rw0 // 2} {rh0 // 2}")
                assert md_cmd is not None and mu_cmd is not None
                clicked_physical.clear()
                md_res = await b_inst.session._wire_executor.execute(md_cmd, roi_fr)
                assert md_res.ok, f"mouse_down failed on ROI frame: {md_res.error}"
                assert b_inst.active_roi is not None, "active_roi must remain active between mouse_down and mouse_up"
                mu_res = await b_inst.session._wire_executor.execute(mu_cmd, roi_fr)
                assert mu_res.ok, f"mouse_up failed on ROI frame: {mu_res.error}"
                assert b_inst.active_roi is None, "active_roi must auto-reset after mouse_up"
                assert len(clicked_physical) == 2, f"Expected mouse_down + mouse_up via proxied executor, got {clicked_physical}"
                await b_inst._handle_commands([{"cmd_id": "z2", "line": "zoom_out"}])
                assert b_inst.active_roi is None

                # 7. Verify Playfast execution config patch (`/v1/config` playfast block),
                #    step-1 `say` without `done` continuation, and Persistent Goal Supervisor closed loop!
                b_inst._apply_playfast_config({
                    "max_steps_per_task": 12,
                    "click_hover_ms": 25,
                    "click_hold_ms": 40,
                    "remote_esc_stop": False,
                })
                assert b_inst.max_steps_per_task == 12
                assert b_inst.session.runtime.cfg.agent.max_steps_per_task == 12
                assert b_inst.click_hover_ms == 25 and b_inst.click_hold_ms == 40
                # Use 2-step budget for fast test execution of max_steps -> Goal round 2 auto-continuation.
                b_inst.session.runtime.cfg.agent.max_steps_per_task = 2

                class _GoalTestLLM:
                    def __init__(self) -> None:
                        self.fast_turn = 0
                        self.last_usage: dict[str, int] = {"prompt_tokens": 120, "completion_tokens": 12}
                        self.last_ttft_ms: float = 8.0

                    def for_session(self, session_id: str) -> "_GoalTestLLM":
                        return self

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.fast_turn += 1
                        if self.fast_turn <= 2:
                            # Round 1 hits max_steps=2 -> Goal Supervisor must auto-continue Round 2!
                            yield "wait 50\n"
                        elif self.fast_turn == 3:
                            # Round 2 encounters a human blocker -> must auto-pause goal!
                            yield 'say "[GOAL_BLOCKED] 需要手动完成安全验证"\ndone "blocked"\n'
                        elif self.fast_turn == 4:
                            # Resumed Round 3 step 1: test step-1 say WITHOUT done -> must NOT stop early!
                            yield 'say "验证已通过，正在结算"\n'
                        else:
                            # Round 3 continuation completes the overall goal!
                            yield 'say "[GOAL_DONE] 已完成整局目标"\ndone "[GOAL_DONE] all finished"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        if self.fast_turn <= 2 or self.fast_turn == 4:
                            body = '{"task_completed": false, "should_continue": true, "next_action_plan": "continue"}'
                        else:
                            body = '{"task_completed": true, "should_continue": false, "next_action_plan": ""}'
                        return LLMCallResult(
                            content=body,
                            reasoning_content="",
                            ttft_ms=5.0,
                            elapsed_ms=10.0,
                            usage={"prompt_tokens": 100, "completion_tokens": 14},
                        )

                    async def aclose(self) -> None:
                        return None

                goal_llm = _GoalTestLLM()
                b_inst.session.runtime.llm = goal_llm
                b_inst.session.runtime.reflector.llm = goal_llm
                b_inst.goal_done_autoclear_s = 0.18
                ui_events.clear()

                # Start persistent goal -> Round 1 hits max_steps(2) -> auto-continues Round 2 -> hits [GOAL_BLOCKED] -> pauses!
                await b_inst.handle_pipe_message(
                    hb.MSG_WS_JSON,
                    json.dumps({"type": "goal.set", "data": {"text": "完整打完一局排位", "active": True}}).encode("utf-8"),
                )
                for _ in range(150):
                    if b_inst.goal_state == "paused" and b_inst.goal_round >= 2:
                        break
                    await asyncio.sleep(0.03)
                assert b_inst.goal_round == 2, f"Expected auto-continuation into round 2, got round={b_inst.goal_round}"
                assert b_inst.goal_state == "paused", f"Expected goal auto-paused on [GOAL_BLOCKED], got {b_inst.goal_state}"
                blocked_evs = [
                    e["data"] for e in ui_events
                    if e.get("type") == "goal.updated" and e.get("data", {}).get("blocked")
                ]
                assert blocked_evs, f"Expected blocked goal.updated event, got {ui_events}"
                say_texts = [e["data"].get("text", "") for e in ui_events if e.get("type") == "say"]
                assert all("[GOAL_BLOCKED]" not in t for t in say_texts), f"Raw tag leaked into UI say: {say_texts}"

                # Resume goal -> Round 3 finishes with [GOAL_DONE] -> goal_state == "done"!
                await b_inst.handle_pipe_message(
                    hb.MSG_WS_JSON,
                    json.dumps({"type": "goal.resume", "data": {}}).encode("utf-8"),
                )
                for _ in range(120):
                    if b_inst.goal_state == "done":
                        break
                    await asyncio.sleep(0.03)
                assert b_inst.goal_state == "done", f"Expected goal_state == done, got {b_inst.goal_state}"

                # Choice 2: Goal Bar automatically clears 3s (0.18s in test) after completion!
                for _ in range(40):
                    if b_inst.goal_text == "":
                        break
                    await asyncio.sleep(0.03)
                assert b_inst.goal_text == "" and b_inst.goal_state == "", (
                    f"Expected auto-cleared goal after completion, got text={b_inst.goal_text!r} state={b_inst.goal_state!r}"
                )

                # Choice A + natural language `goal_set` / `goal_pause` / `goal_clear` wire commands from AI!
                assert parse_action_line('goal_set "盯紧下载完成并点安装"') is not None
                await b_inst._handle_commands([{"cmd_id": "g1", "line": 'goal_set "盯紧下载完成并点安装"'}])
                assert b_inst.goal_text == "盯紧下载完成并点安装" and b_inst.goal_state == "running"
                await b_inst._handle_commands([{"cmd_id": "g2", "line": "goal_pause"}])
                assert b_inst.goal_state == "paused"
                await b_inst._handle_commands([{"cmd_id": "g3", "line": "goal_clear"}])
                assert b_inst.goal_text == "" and b_inst.goal_state == ""

                # Verify `wait` refreshes `latest_app_frame` even when `live_on == False` (voice paused)!
                b_inst.live_on = False
                before_wait_seq = b_inst.session.latest_app_seq
                before_wait_ts = b_inst.session.latest_app_frame.ts if b_inst.session.latest_app_frame else 0.0
                await asyncio.sleep(0.02)
                await b_inst._handle_commands([{"cmd_id": "w1", "line": "wait 30"}])
                await asyncio.sleep(0.03)
                assert b_inst.session.latest_app_seq > before_wait_seq, (
                    f"wait did not publish a fresh frame when live_on=False: {b_inst.session.latest_app_seq} <= {before_wait_seq}"
                )
                assert b_inst.session.latest_app_frame is not None and b_inst.session.latest_app_frame.ts > before_wait_ts

                # Verify Apex Pro-Gamer mouse kinematics, zero start/end drift, 5-stage drag,
                # DSML `drag(x, y, x2, y2)` alias, and `long_press X Y [MS]`!
                from plugins.win_desktop import create_playfast_windows_executor
                import plugins.win_desktop as win_desk_mod

                dsml_drag = (
                    '<｜DSML｜ invoke name="drag">'
                    '<｜DSML｜ parameter name="x">400</｜DSML｜ parameter>'
                    '<｜DSML｜ parameter name="y">385</｜DSML｜ parameter>'
                    '<｜DSML｜ parameter name="x2">700</｜DSML｜ parameter>'
                    '<｜DSML｜ parameter name="y2">520</｜DSML｜ parameter>'
                    '</｜DSML｜ invoke>'
                )
                parsed_dsml_drag = parse_action_line(dsml_drag)
                assert parsed_dsml_drag is not None and parsed_dsml_drag.verb == "drag", f"DSML drag failed: {parsed_dsml_drag}"
                assert parsed_dsml_drag.args == {"x1": 400, "y1": 385, "x2": 700, "y2": 520}

                lp_cmd = parse_action_line("long_press 512 288 120")
                assert lp_cmd is not None and lp_cmd.verb == "long_press" and lp_cmd.args == {"x": 512, "y": 288, "ms": 120}

                if sys.platform == "win32":
                    import time as _tmod
                    from skydive_agent.types import ScreenFrame

                    recorded_batches: list[tuple[float, list[tuple[int, int, int, int]]]] = []

                    class _RecordingInputProxy:
                        def send_inputs(self, batch: list[Any]) -> None:
                            ts = _tmod.perf_counter()
                            events = [
                                (int(it.type), int(it.u.mi.dwFlags), int(it.u.mi.dx), int(it.u.mi.dy))
                                for it in batch
                            ]
                            recorded_batches.append((ts, events))

                    orig_read_cursor = win_desk_mod._read_os_cursor_pos
                    orig_list_disps = win_exec_mod.list_windows_displays
                    win_desk_mod._read_os_cursor_pos = lambda: (100, 100)
                    win_exec_mod.list_windows_displays = lambda: [
                        {"id": 1, "device": r"\\.\DISPLAY1", "left": 0, "top": 0, "width": 2560, "height": 1080, "primary": True}
                    ]
                    try:
                        kin_ex = create_playfast_windows_executor(
                            input_proxy=_RecordingInputProxy(),
                            display_target="1",
                        )
                        test_fr = ScreenFrame(
                            jpeg_bytes=b"x",
                            width=2560,
                            height=1080,
                            seq=1,
                            display_bounds=(0, 0, 2560, 1080),
                            display_id="1",
                        )
                        vbounds = win_exec_mod.get_windows_virtual_bounds()

                        # 1) Click: curved multi-point trajectory + exact endpoint zero-drift + hover + hold!
                        exp_ax, exp_ay = win_exec_mod.normalize_to_win32_absolute(900, 500, vbounds)
                        click_cmd = parse_action_line("click 900 500")
                        assert click_cmd is not None
                        res_c = await kin_ex.execute(click_cmd, test_fr)
                        assert res_c.ok
                        move_pts = [ev[2:4] for _, batch in recorded_batches for ev in batch if (ev[1] & 0x0001) != 0]
                        assert len(move_pts) >= 5, f"Expected multi-point trajectory, got {len(move_pts)} moves"
                        assert move_pts[-1] == (exp_ax, exp_ay), (
                            f"Zero-drift violation! Final landing {move_pts[-1]} != exact {(exp_ax, exp_ay)}"
                        )
                        down_ts = next(ts for ts, b in recorded_batches for ev in b if (ev[1] & 0x0002) != 0)
                        up_ts = next(ts for ts, b in recorded_batches for ev in b if (ev[1] & 0x0004) != 0)
                        assert (up_ts - down_ts) >= 0.024, f"Click hold too short: {(up_ts - down_ts)*1000:.1f}ms"

                        # 2) 5-stage Drag: stationary grab hold before drag movement + stationary drop hold + exact endpoint!
                        recorded_batches.clear()
                        drag_cmd = parse_action_line("drag 400 385 700 520")
                        assert drag_cmd is not None
                        res_d = await kin_ex.execute(drag_cmd, test_fr)
                        assert res_d.ok
                        d_down_idx = next(i for i, (_, b) in enumerate(recorded_batches) if any((ev[1] & 0x0002) != 0 for ev in b))
                        d_up_idx = next(i for i, (_, b) in enumerate(recorded_batches) if any((ev[1] & 0x0004) != 0 for ev in b))
                        assert d_up_idx > d_down_idx + 3, "Drag did not emit intermediate trajectory between DOWN and UP"
                        grab_hold_s = recorded_batches[d_down_idx + 1][0] - recorded_batches[d_down_idx][0]
                        drop_hold_s = recorded_batches[d_up_idx][0] - recorded_batches[d_up_idx - 1][0]
                        assert grab_hold_s >= 0.035, f"Grab hold too short (moved immediately after press!): {grab_hold_s*1000:.1f}ms"
                        assert drop_hold_s >= 0.035, f"Drop hold too short (released 0ms at target!): {drop_hold_s*1000:.1f}ms"
                        exp_dx2, exp_dy2 = win_exec_mod.normalize_to_win32_absolute(700, 520, vbounds)
                        last_drag_move = recorded_batches[d_up_idx - 1][1][-1][2:4]
                        assert last_drag_move == (exp_dx2, exp_dy2), (
                            f"Drag drop endpoint drifted: {last_drag_move} != {(exp_dx2, exp_dy2)}"
                        )

                        # 3) Long press: holds ~120ms and releases cleanly
                        recorded_batches.clear()
                        res_lp = await kin_ex.execute(lp_cmd, test_fr)
                        assert res_lp.ok
                        lp_down = next(ts for ts, b in recorded_batches for ev in b if (ev[1] & 0x0002) != 0)
                        lp_up = next(ts for ts, b in recorded_batches for ev in b if (ev[1] & 0x0004) != 0)
                        assert (lp_up - lp_down) >= 0.10, f"long_press hold too short: {(lp_up - lp_down)*1000:.1f}ms"
                    finally:
                        win_desk_mod._read_os_cursor_pos = orig_read_cursor
                        win_exec_mod.list_windows_displays = orig_list_disps
            finally:
                await b_inst.ws.close()
                await asyncio.gather(sess_task, return_exceptions=True)

    try:
        asyncio.run(_run_roi_closed_loop_test())
    finally:
        win_exec_mod.capture_windows_image = orig_cap_img
        win_exec_mod.resolve_windows_display = orig_res_disp

    # 8. Windows regression: verify `open_app` escapes even a strict `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`
    #    parent Job Object (without `JOB_OBJECT_LIMIT_BREAKAWAY_OK`), so games/apps like WeGame never die
    #    when remote control disconnects and `host_bridge.py` terminates.
    if sys.platform == "win32":
        import ctypes
        import ctypes.wintypes as wt
        import time

        k32 = ctypes.WinDLL("kernel32", use_last_error=True)

        class _JOB_BASIC(ctypes.Structure):
            _fields_ = [
                ("PerProcessUserTimeLimit", ctypes.c_int64),
                ("PerJobUserTimeLimit", ctypes.c_int64),
                ("LimitFlags", wt.DWORD),
                ("MinimumWorkingSetSize", ctypes.c_size_t),
                ("MaximumWorkingSetSize", ctypes.c_size_t),
                ("ActiveProcessLimit", wt.DWORD),
                ("Affinity", ctypes.c_size_t),
                ("PriorityClass", wt.DWORD),
                ("SchedulingClass", wt.DWORD),
            ]

        class _IO_COUNTERS(ctypes.Structure):
            _fields_ = [("c", ctypes.c_uint64 * 6)]

        class _JOB_EXT(ctypes.Structure):
            _fields_ = [
                ("BasicLimitInformation", _JOB_BASIC),
                ("IoInfo", _IO_COUNTERS),
                ("ProcessMemoryLimit", ctypes.c_size_t),
                ("JobMemoryLimit", ctypes.c_size_t),
                ("PeakProcessMemoryUsed", ctypes.c_size_t),
                ("PeakJobMemoryUsed", ctypes.c_size_t),
            ]

        with tempfile.TemporaryDirectory(prefix="pf_job_survive_") as jdir:
            pid_path = Path(jdir) / "spawned_pid.txt"
            helper_py = Path(jdir) / "detached_target.py"
            helper_py.write_text(
                f"import os, time\nopen({str(pid_path)!r}, 'w').write(str(os.getpid()))\ntime.sleep(15)\n",
                encoding="utf-8",
            )
            launcher_bat = Path(jdir) / "launch_target.bat"
            launcher_bat.write_text(
                f'@echo off\n"{sys.executable}" "{helper_py}"\n',
                encoding="utf-8",
            )
            worker_py = Path(jdir) / "in_job_worker.py"
            worker_py.write_text(
                "import asyncio, sys\n"
                f"sys.path.insert(0, {str(upstream)!r})\n"
                f"sys.path.insert(0, {str(bridge.parent)!r})\n"
                "import host_bridge as hb\n"
                "hb._install_upstream_roi_hooks()\n"
                "from skydive_agent.actions.windows_executor import WindowsExecutor\n"
                "ex = WindowsExecutor(app_open_wait_ms=0)\n"
                f"asyncio.run(ex._open_app({str(launcher_bat)!r}))\n",
                encoding="utf-8",
            )

            job = k32.CreateJobObjectW(None, None)
            assert job, "CreateJobObjectW failed"
            jinfo = _JOB_EXT()
            jinfo.BasicLimitInformation.LimitFlags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            assert k32.SetInformationJobObject(job, 9, ctypes.byref(jinfo), ctypes.sizeof(jinfo))

            child = subprocess.Popen(
                [sys.executable, str(worker_py)],
                creationflags=0x00000004 | 0x08000000,  # CREATE_SUSPENDED | CREATE_NO_WINDOW
            )
            h_child = k32.OpenProcess(0x1F0FFF, False, child.pid)
            assert h_child and k32.AssignProcessToJobObject(job, h_child)
            ctypes.WinDLL("ntdll").NtResumeProcess(h_child)
            k32.CloseHandle(h_child)
            child.wait(timeout=15)
            assert child.returncode == 0

            for _ in range(50):
                if pid_path.is_file() and pid_path.read_text(encoding="utf-8").strip():
                    break
                time.sleep(0.1)
            assert pid_path.is_file(), "open_app detached target did not write PID"
            spawned_pid = int(pid_path.read_text(encoding="utf-8").strip())

            # Closing the Job handle simulates remote disconnect tearing down the host worker Job.
            k32.CloseHandle(job)
            time.sleep(0.4)

            h_spawned = k32.OpenProcess(0x1000 | 0x0001, False, spawned_pid)
            assert h_spawned, "Spawned app process disappeared on Job close"
            exit_code = wt.DWORD(0)
            assert k32.GetExitCodeProcess(h_spawned, ctypes.byref(exit_code))
            still_alive = exit_code.value == 259  # STILL_ACTIVE
            k32.TerminateProcess(h_spawned, 0)
            k32.CloseHandle(h_spawned)
            assert still_alive, f"App launched via open_app was killed by Job close (code={exit_code.value})"

    # 9. Verify modular `plugins/` registry and fault isolation (a failing plugin never crashes HostBridge).
    default_names = [p.name for p in hb.DEFAULT_PLUGIN_MANAGER.plugins]
    assert default_names == ["runtime_guards", "roi_zoom", "goal_supervisor", "win_desktop"], default_names
    assert hb.DEFAULT_PLUGIN_MANAGER.degraded == {}, hb.DEFAULT_PLUGIN_MANAGER.degraded

    isolated_mgr = hb.PluginManager()

    class _BrokenPlugin(hb.BridgePlugin):
        name = "broken_experimental"

        def install_upstream_hooks(self, manager: hb.PluginManager) -> None:
            raise RuntimeError("simulated upstream anchor mismatch")

    class _HealthyNotePlugin(hb.BridgePlugin):
        name = "healthy_note"

        def enrich_memory_turn(self, text: str, frame: Any, extra_frames: list[Any] | None, bridge: Any) -> str:
            return text + "\n[HealthyPlugin: ok]"

    isolated_mgr.register(_BrokenPlugin())
    isolated_mgr.register(_HealthyNotePlugin())
    isolated_mgr.install_all_upstream_hooks()
    assert "broken_experimental" in isolated_mgr.degraded
    assert "healthy_note" in isolated_mgr.installed
    enriched = isolated_mgr.enrich_memory_turn("Screenshot: 1280x720", None, None)
    assert "[HealthyPlugin: ok]" in enriched

    print("test_host_bridge: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
