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

                # Verify Minimalist Prompt Surface (zero new mouse tool names, no `long_press`/`hover`/`triple_click`
                # prompt bloat), zero goal-state noise when no goal is active, full mouse parser/wire round-trips,
                # stateful `mouse_down` -> `move` -> `mouse_up`, and anti-stuck-button lifecycle release!
                import skydive_agent.agent.prompts as prompts_mod
                import skydive_agent.api.skydive_session as session_mod
                from plugins.goal_supervisor import format_goal_state_note
                from plugins.win_desktop import create_playfast_windows_executor

                win_prompt = prompts_mod.build_system_prompt("windows", coord_space="pixel")
                assert "long_press" not in win_prompt, "Prompt bloat: long_press should NOT be in System Prompt"
                assert "triple_click" not in win_prompt, "Prompt bloat: triple_click should NOT be in System Prompt"
                assert "click X Y [left|right|middle] [MS]" in win_prompt
                assert "drag X1 Y1 X2 Y2 [left|right|middle]" in win_prompt
                assert "mouse_down X Y [left|right|middle]" in win_prompt
                assert "mouse_up [X Y]" in win_prompt

                # When no goal is active, `format_goal_state_note` must add 0 characters of context noise!
                assert b_inst.goal_text == ""
                assert format_goal_state_note("Screenshot: 1280x720", b_inst) == "Screenshot: 1280x720"

                dsml_drag = (
                    '<｜DSML｜ invoke name="drag">'
                    '<｜DSML｜ parameter name="x">400</｜DSML｜ parameter>'
                    '<｜DSML｜ parameter name="y">385</｜DSML｜ parameter>'
                    '<｜DSML｜ parameter name="x2">700</｜DSML｜ parameter>'
                    '<｜DSML｜ parameter name="y2">520</｜DSML｜ parameter>'
                    '<｜DSML｜ parameter name="button">right</｜DSML｜ parameter>'
                    '</｜DSML｜ invoke>'
                )
                parsed_dsml_drag = parse_action_line(dsml_drag)
                assert parsed_dsml_drag is not None and parsed_dsml_drag.verb == "drag", f"DSML drag failed: {parsed_dsml_drag}"
                assert parsed_dsml_drag.args == {"x1": 400, "y1": 385, "x2": 700, "y2": 520, "button": "right"}

                timed_click = parse_action_line("click 512 288 right 160")
                assert timed_click is not None and timed_click.args == {"x": 512, "y": 288, "button": "right", "ms": 160}
                multi_drag = parse_action_line("drag 100 100 220 180 360 260 middle")
                assert multi_drag is not None and multi_drag.args["button"] == "middle"
                assert multi_drag.args["points"] == [[100, 100], [220, 180], [360, 260]]
                inplace_up = parse_action_line("mouse_up")
                assert inplace_up is not None and inplace_up.verb == "mouse_up" and inplace_up.args == {}
                down_mid = parse_action_line("mouse_down 320 240 middle")
                assert down_mid is not None and down_mid.args == {"x": 320, "y": 240, "button": "middle"}
                lp_cmd = parse_action_line("long_press 512 288 120")
                assert lp_cmd is not None and lp_cmd.verb == "long_press" and lp_cmd.args == {"x": 512, "y": 288, "ms": 120}

                # Verify wire round-trip preserves hold MS, button, multi-point drag, and coordinate-free mouse_up!
                wire_tc, _ = session_mod.translate_command_to_skydive(timed_click, b_inst.latest_frame, coord_space="pixel")
                assert wire_tc is not None
                reparsed_tc = parse_action_line(wire_tc)
                assert reparsed_tc is not None and reparsed_tc.args.get("button") == "right" and reparsed_tc.args.get("ms") == 160
                wire_md, _ = session_mod.translate_command_to_skydive(multi_drag, b_inst.latest_frame, coord_space="pixel")
                assert wire_md is not None and parse_action_line(wire_md).args.get("button") == "middle"
                assert len(parse_action_line(wire_md).args.get("points", [])) == 3
                wire_up, wire_up_tgt = session_mod.translate_command_to_skydive(inplace_up, b_inst.latest_frame, coord_space="pixel")
                assert wire_up == "mouse_up" and wire_up_tgt is None

                if sys.platform == "win32":
                    import time as _tmod
                    import os_backend.windows as win_os_mod
                    from skydive_agent.types import ActionResult, ScreenFrame

                    # Verify red crosshair annotation covers `mouse_down` and `long_press`!
                    _, marker_md = b_inst.session.runtime._annotate_pointer_marker(
                        b_inst.latest_frame,
                        [ActionResult(command=down_mid, ok=True, elapsed_ms=10.0)],
                        coord_space="pixel",
                    )
                    assert marker_md == (320, 240), f"Expected crosshair at (320, 240) for mouse_down, got {marker_md}"

                    recorded_batches: list[tuple[float, list[tuple[int, int, int, int]]]] = []

                    class _RecordingInputProxy:
                        def send_inputs(self, batch: list[Any]) -> None:
                            ts = _tmod.perf_counter()
                            events = [
                                (int(it.type), int(it.u.mi.dwFlags), int(it.u.mi.dx), int(it.u.mi.dy))
                                for it in batch
                            ]
                            recorded_batches.append((ts, events))

                    orig_read_cursor = win_os_mod.read_os_cursor_pos
                    orig_list_disps = win_exec_mod.list_windows_displays
                    cursor_state = [100, 100]
                    win_os_mod.read_os_cursor_pos = lambda: (cursor_state[0], cursor_state[1])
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

                        # 3) Timed click (`click X Y right 160`): holds right button ~160ms and releases cleanly
                        recorded_batches.clear()
                        res_tc = await kin_ex.execute(timed_click, test_fr)
                        assert res_tc.ok
                        r_down = next(ts for ts, b in recorded_batches for ev in b if (ev[1] & 0x0008) != 0)
                        r_up = next(ts for ts, b in recorded_batches for ev in b if (ev[1] & 0x0010) != 0)
                        assert (r_up - r_down) >= 0.135, f"Timed right click hold too short: {(r_up - r_down)*1000:.1f}ms"

                        # 4) Anti-stuck lifecycle guard: `mouse_down` left dangling -> `task.outcome` auto-releases!
                        recorded_batches.clear()
                        prev_b_ex = b_inst.executor
                        b_inst.executor = kin_ex
                        try:
                            await kin_ex.execute(down_mid, test_fr)
                            assert kin_ex.held_buttons_snapshot() == ("middle",)
                            b_inst.plugins.dispatch_server_ws(
                                b_inst, "task.outcome", {"outcome": "cancelled"}, {"type": "task.outcome", "data": {}}
                            )
                            assert kin_ex.held_buttons_snapshot() == (), "Held button stayed stuck after task.outcome!"
                            assert any((ev[1] & 0x0040) != 0 for _, b in recorded_batches for ev in b), (
                                "Expected automatic MIDDLEDOWN->MIDDLEUP release on task.outcome"
                            )
                        finally:
                            b_inst.executor = prev_b_ex
                    finally:
                        win_os_mod.read_os_cursor_pos = orig_read_cursor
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
    assert default_names == [
        "runtime_guards",
        "roi_zoom",
        "goal_supervisor",
        "win_desktop",
        "desktop_perception",
        "desktop_shortcuts",
        "action_guard",
        "dual_brain",
        "playbook",
    ], default_names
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

    # 10. Architectural Guard (`docs/miniskydive-upstream-sync.md` §一.2):
    #     `host_bridge.py` and `plugins/*.py` MUST stay strictly OS-agnostic and route via `os_backend/`.
    forbidden_os_tokens = (
        "ctypes.windll",
        "actions.windows_executor",
        "actions.linux_executor",
        "import msvcrt",
        "powershell.exe",
        "xdotool",
        "wmctrl",
        "libX11",
    )
    os_agnostic_files = [bridge, *sorted((bridge.parent / "plugins").glob("*.py"))]
    for py_file in os_agnostic_files:
        src_txt = py_file.read_text(encoding="utf-8")
        for tok in forbidden_os_tokens:
            assert tok not in src_txt, f"OS-abstraction violation: {py_file.name} directly references {tok!r}"

    from os_backend import create_host_os_backend, get_host_os_backend

    active_os = get_host_os_backend()
    snap = active_os.query_desktop_state()
    assert snap.is_elevated in (True, False, None)
    assert snap.has_text_caret in (True, False, None)
    assert snap.ime_mode in ("en", "cjk", "unknown")
    assert snap.cursor_busy in (True, False, None)
    linux_os = create_host_os_backend("linux")
    assert linux_os.device_target == "linux"
    assert linux_os.is_cursor_busy() is None

    # 11. REAL Native Win32 Window End-to-End Mouse Verification (NO mocks on `SendInput` or `GetCursorPos`!):
    #     Creates an actual top-level Win32 popup window, injects every mouse pattern via real OS `SendInput`,
    #     and asserts directly on the `WM_MOUSEMOVE / WM_*BUTTONDOWN / WM_*BUTTONUP / WM_MOUSEWHEEL` stream
    #     delivered by the Windows kernel message queue.
    if sys.platform == "win32":
        import ctypes
        import ctypes.wintypes as wt
        import math
        import os
        import threading
        import time
        from skydive_agent.actions.parser import parse_action_line
        from skydive_agent.types import ScreenFrame

        u32 = ctypes.windll.user32
        k32 = ctypes.windll.kernel32
        active_os.init_process_environment()

        orig_pt = wt.POINT()
        has_interactive_desktop = bool(u32.GetCursorPos(ctypes.byref(orig_pt)))
        if has_interactive_desktop:
            LRESULT = ctypes.c_ssize_t
            WPARAM = ctypes.c_size_t
            LPARAM = ctypes.c_ssize_t
            WNDPROC = ctypes.WINFUNCTYPE(LRESULT, wt.HWND, wt.UINT, WPARAM, LPARAM)

            u32.DefWindowProcW.argtypes = [wt.HWND, wt.UINT, WPARAM, LPARAM]
            u32.DefWindowProcW.restype = LRESULT
            u32.RegisterClassExW.restype = wt.ATOM
            u32.CreateWindowExW.argtypes = [
                wt.DWORD, wt.LPCWSTR, wt.LPCWSTR, wt.DWORD,
                ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                wt.HWND, wt.HANDLE, wt.HANDLE, wt.LPVOID,
            ]
            u32.CreateWindowExW.restype = wt.HWND
            u32.PostMessageW.argtypes = [wt.HWND, wt.UINT, WPARAM, LPARAM]
            u32.PostMessageW.restype = wt.BOOL

            class _WNDCLASSEXW(ctypes.Structure):
                _fields_ = [
                    ("cbSize", wt.UINT),
                    ("style", wt.UINT),
                    ("lpfnWndProc", WNDPROC),
                    ("cbClsExtra", ctypes.c_int),
                    ("cbWndExtra", ctypes.c_int),
                    ("hInstance", wt.HANDLE),
                    ("hIcon", wt.HANDLE),
                    ("hCursor", wt.HANDLE),
                    ("hbrBackground", wt.HANDLE),
                    ("lpszMenuName", wt.LPCWSTR),
                    ("lpszClassName", wt.LPCWSTR),
                    ("hIconSm", wt.HANDLE),
                ]

            WM_CLOSE = 0x0010
            WM_DESTROY = 0x0002
            WM_MOUSEMOVE = 0x0200
            WM_LBUTTONDOWN = 0x0201
            WM_LBUTTONUP = 0x0202
            WM_RBUTTONDOWN = 0x0204
            WM_RBUTTONUP = 0x0205
            WM_MBUTTONDOWN = 0x0207
            WM_MBUTTONUP = 0x0208
            WM_MOUSEWHEEL = 0x020A
            MK_LBUTTON = 0x0001
            MK_RBUTTON = 0x0002
            TRACKED_MSGS = frozenset({
                WM_MOUSEMOVE, WM_LBUTTONDOWN, WM_LBUTTONUP,
                WM_RBUTTONDOWN, WM_RBUTTONUP, WM_MBUTTONDOWN, WM_MBUTTONUP, WM_MOUSEWHEEL,
            })

            disps = active_os.list_displays()
            prim = next((d for d in disps if d.get("primary")), disps[0])
            mon_l, mon_t, mon_w, mon_h = int(prim["left"]), int(prim["top"]), int(prim["width"]), int(prim["height"])
            disp_id = str(prim["id"])
            win_x = mon_l + max(60, min(160, mon_w // 8))
            win_y = mon_t + max(60, min(140, mon_h // 8))
            win_w, win_h = 420, 320

            wm_lock = threading.Lock()
            wm_events: list[tuple[float, int, int, int, int]] = []
            hwnd_holder: list[int] = []
            ready_ev = threading.Event()

            @WNDPROC
            def _wnd_proc(hwnd: int, msg: int, wparam: int, lparam: int) -> int:
                if msg in TRACKED_MSGS:
                    ts = time.perf_counter()
                    lx = ctypes.c_short(lparam & 0xFFFF).value
                    ly = ctypes.c_short((lparam >> 16) & 0xFFFF).value
                    if msg == WM_MOUSEWHEEL:
                        sx, sy = int(lx), int(ly)
                    else:
                        pt = wt.POINT(lx, ly)
                        u32.ClientToScreen(hwnd, ctypes.byref(pt))
                        sx, sy = int(pt.x), int(pt.y)
                    with wm_lock:
                        wm_events.append((ts, int(msg), int(wparam), sx, sy))
                    return 0
                if msg == WM_CLOSE:
                    u32.DestroyWindow(hwnd)
                    return 0
                if msg == WM_DESTROY:
                    u32.PostQuitMessage(0)
                    return 0
                return u32.DefWindowProcW(hwnd, msg, wparam, lparam)

            cls_name = f"PlayfastMouseTestWnd_{os.getpid()}"

            def _win_thread() -> None:
                active_os.init_process_environment()
                k32.GetModuleHandleW.argtypes = [wt.LPCWSTR]
                k32.GetModuleHandleW.restype = wt.HANDLE
                hinst = k32.GetModuleHandleW(None)
                wc = _WNDCLASSEXW()
                wc.cbSize = ctypes.sizeof(_WNDCLASSEXW)
                wc.lpfnWndProc = _wnd_proc
                wc.hInstance = hinst
                wc.lpszClassName = cls_name
                u32.RegisterClassExW(ctypes.byref(wc))
                # WS_EX_TOPMOST | WS_EX_TOOLWINDOW, WS_POPUP | WS_VISIBLE
                hwnd = u32.CreateWindowExW(
                    0x00000008 | 0x00000080,
                    cls_name,
                    "PlayfastMouseVerify",
                    0x80000000 | 0x10000000,
                    win_x,
                    win_y,
                    win_w,
                    win_h,
                    None,
                    None,
                    hinst,
                    None,
                )
                hwnd_holder.append(int(hwnd or 0))
                ready_ev.set()
                if not hwnd:
                    return
                msg = wt.MSG()
                while u32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
                    u32.TranslateMessage(ctypes.byref(msg))
                    u32.DispatchMessageW(ctypes.byref(msg))

            wt_thread = threading.Thread(target=_win_thread, daemon=True)
            wt_thread.start()
            ready_ev.wait(timeout=5.0)
            assert hwnd_holder and hwnd_holder[0], "Failed to create real Win32 test window"
            test_hwnd = hwnd_holder[0]
            time.sleep(0.05)

            real_ex = active_os.create_executor(input_proxy=None, display_target=disp_id)
            real_fr = ScreenFrame(
                jpeg_bytes=b"x",
                width=mon_w,
                height=mon_h,
                seq=1,
                display_bounds=(mon_l, mon_t, mon_w, mon_h),
                display_id=disp_id,
            )

            def _snap_events() -> list[tuple[float, int, int, int, int]]:
                time.sleep(0.025)
                with wm_lock:
                    out = list(wm_events)
                    wm_events.clear()
                return out

            async def _run_real_os_mouse_suite() -> None:
                # Start cursor inside top-left corner of our topmost test window
                u32.SetCursorPos(win_x + 25, win_y + 25)
                _snap_events()

                # (A) Crisp Click (`click X Y`) -> curved WM_MOUSEMOVE + exact zero-drift WM_LBUTTONDOWN/UP!
                cx1, cy1 = (win_x - mon_l) + 190, (win_y - mon_t) + 130
                sx1, sy1 = mon_l + cx1, mon_t + cy1
                assert (await real_ex.execute(parse_action_line(f"click {cx1} {cy1}"), real_fr)).ok
                evs = _snap_events()
                moves = [e for e in evs if e[1] == WM_MOUSEMOVE]
                downs = [e for e in evs if e[1] == WM_LBUTTONDOWN]
                ups = [e for e in evs if e[1] == WM_LBUTTONUP]
                if not downs:
                    # Headless/locked CI desktop where SendInput is blocked by Winlogon
                    print("[WIN32_REAL_WINDOW_TEST] Skipped (locked/non-interactive input desktop)")
                    return
                assert len(moves) >= 4, f"Expected smooth multi-point WM_MOUSEMOVE, got {len(moves)}"
                assert (downs[0][3], downs[0][4]) == (sx1, sy1), f"Click drift: {(downs[0][3], downs[0][4])} != {(sx1, sy1)}"
                assert (ups[0][3], ups[0][4]) == (sx1, sy1), f"Click release drift: {(ups[0][3], ups[0][4])} != {(sx1, sy1)}"
                assert (ups[0][0] - downs[0][0]) >= 0.024

                # (B) Single-Point Timed Hold (`click X Y 150`) -> holds >=125ms at exact coordinate then releases!
                cx2, cy2 = (win_x - mon_l) + 260, (win_y - mon_t) + 110
                sx2, sy2 = mon_l + cx2, mon_t + cy2
                assert (await real_ex.execute(parse_action_line(f"click {cx2} {cy2} 150"), real_fr)).ok
                evs = _snap_events()
                downs = [e for e in evs if e[1] == WM_LBUTTONDOWN]
                ups = [e for e in evs if e[1] == WM_LBUTTONUP]
                assert len(downs) == 1 and len(ups) == 1
                assert (downs[0][3], downs[0][4]) == (sx2, sy2) and (ups[0][3], ups[0][4]) == (sx2, sy2)
                assert (ups[0][0] - downs[0][0]) >= 0.125, f"Timed click hold too short: {(ups[0][0]-downs[0][0])*1000:.1f}ms"

                # (C) 5-Stage Left Drag & Right Drag (`drag X1 Y1 X2 Y2` & `drag ... right`)!
                dx1, dy1 = (win_x - mon_l) + 70, (win_y - mon_t) + 80
                dx2, dy2 = (win_x - mon_l) + 330, (win_y - mon_t) + 220
                sdx1, sdy1, sdx2, sdy2 = mon_l + dx1, mon_t + dy1, mon_l + dx2, mon_t + dy2
                assert (await real_ex.execute(parse_action_line(f"drag {dx1} {dy1} {dx2} {dy2}"), real_fr)).ok
                evs = _snap_events()
                d_idx = next(i for i, e in enumerate(evs) if e[1] == WM_LBUTTONDOWN)
                u_idx = next(i for i, e in enumerate(evs) if e[1] == WM_LBUTTONUP)
                drag_moves = [e for e in evs[d_idx + 1 : u_idx] if e[1] == WM_MOUSEMOVE and (e[2] & MK_LBUTTON)]
                assert len(drag_moves) >= 5, f"Expected MK_LBUTTON WM_MOUSEMOVE stream during drag, got {len(drag_moves)}"
                assert (evs[d_idx][3], evs[d_idx][4]) == (sdx1, sdy1)
                assert (evs[u_idx][3], evs[u_idx][4]) == (sdx2, sdy2)
                first_at_drop = next((e[0] for e in drag_moves if (e[3], e[4]) == (sdx2, sdy2)), drag_moves[-1][0])
                assert (drag_moves[0][0] - evs[d_idx][0]) >= 0.028, (
                    f"Grab hold too short on real Win32 window: {(drag_moves[0][0] - evs[d_idx][0])*1000:.1f}ms"
                )
                assert (evs[u_idx][0] - first_at_drop) >= 0.028, (
                    f"Drop hold too short on real Win32 window: {(evs[u_idx][0] - first_at_drop)*1000:.1f}ms "
                    f"tail={[(round((e[0]-evs[0][0])*1000,1), hex(e[1]), e[3], e[4]) for e in evs[max(0, u_idx-5):u_idx+1]]}"
                )

                assert (await real_ex.execute(parse_action_line(f"drag {dx2} {dy2} {dx1} {dy1} right"), real_fr)).ok
                evs_r = _snap_events()
                rd_idx = next(i for i, e in enumerate(evs_r) if e[1] == WM_RBUTTONDOWN)
                ru_idx = next(i for i, e in enumerate(evs_r) if e[1] == WM_RBUTTONUP)
                r_moves = [e for e in evs_r[rd_idx + 1 : ru_idx] if e[1] == WM_MOUSEMOVE and (e[2] & MK_RBUTTON)]
                assert len(r_moves) >= 4 and (evs_r[ru_idx][3], evs_r[ru_idx][4]) == (sdx1, sdy1)

                # (D) Multi-Waypoint Continuous Hold-Drag (`stroke X1 Y1 X2 Y2 X3 Y3`)!
                wx1, wy1 = (win_x - mon_l) + 60, (win_y - mon_t) + 250
                wx2, wy2 = (win_x - mon_l) + 210, (win_y - mon_t) + 70
                wx3, wy3 = (win_x - mon_l) + 360, (win_y - mon_t) + 250
                assert (await real_ex.execute(parse_action_line(f"stroke {wx1} {wy1} {wx2} {wy2} {wx3} {wy3}"), real_fr)).ok
                evs_s = _snap_events()
                sd_idx = next(i for i, e in enumerate(evs_s) if e[1] == WM_LBUTTONDOWN)
                su_idx = next(i for i, e in enumerate(evs_s) if e[1] == WM_LBUTTONUP)
                s_moves = [e for e in evs_s[sd_idx + 1 : su_idx] if e[1] == WM_MOUSEMOVE and (e[2] & MK_LBUTTON)]
                assert (evs_s[sd_idx][3], evs_s[sd_idx][4]) == (mon_l + wx1, mon_t + wy1)
                assert (evs_s[su_idx][3], evs_s[su_idx][4]) == (mon_l + wx3, mon_t + wy3)
                min_mid_dist = min(math.hypot(e[3] - (mon_l + wx2), e[4] - (mon_t + wy2)) for e in s_moves)
                assert min_mid_dist <= 8.0, f"Multi-point stroke missed intermediate waypoint: min_dist={min_mid_dist:.1f}px"

                # (E) Stepwise Continuous Hold -> Drag Preview -> In-Place Coordinate-Free Release
                #     (`mouse_down X1 Y1` -> `move X2 Y2` -> `mouse_up`)!
                hx1, hy1 = (win_x - mon_l) + 90, (win_y - mon_t) + 150
                hx2, hy2 = (win_x - mon_l) + 295, (win_y - mon_t) + 175
                assert (await real_ex.execute(parse_action_line(f"mouse_down {hx1} {hy1}"), real_fr)).ok
                evs_md = _snap_events()
                assert any(e[1] == WM_LBUTTONDOWN and (e[3], e[4]) == (mon_l + hx1, mon_t + hy1) for e in evs_md)
                assert not any(e[1] == WM_LBUTTONUP for e in evs_md), "mouse_down prematurely released button!"
                assert real_ex.held_buttons_snapshot() == ("left",)

                assert (await real_ex.execute(parse_action_line(f"move {hx2} {hy2}"), real_fr)).ok
                evs_mv = _snap_events()
                held_moves = [e for e in evs_mv if e[1] == WM_MOUSEMOVE and (e[2] & MK_LBUTTON)]
                assert len(held_moves) >= 4 and (held_moves[-1][3], held_moves[-1][4]) == (mon_l + hx2, mon_t + hy2)
                assert not any(e[1] == WM_LBUTTONUP for e in evs_mv)

                assert (await real_ex.execute(parse_action_line("mouse_up"), real_fr)).ok
                evs_mu = _snap_events()
                mu_ups = [e for e in evs_mu if e[1] == WM_LBUTTONUP]
                assert len(mu_ups) == 1 and (mu_ups[0][3], mu_ups[0][4]) == (mon_l + hx2, mon_t + hy2)
                assert real_ex.held_buttons_snapshot() == ()

                # (F) Anti-Stuck-Button Emergency Release (`mouse_down X Y middle` -> `release_held_inputs`)!
                assert (await real_ex.execute(parse_action_line(f"mouse_down {hx2} {hy2} middle"), real_fr)).ok
                evs_mb = _snap_events()
                assert any(e[1] == WM_MBUTTONDOWN for e in evs_mb) and real_ex.held_buttons_snapshot() == ("middle",)
                released_cnt = active_os.release_held_inputs(real_ex)
                evs_rel = _snap_events()
                assert released_cnt == 1 and any(e[1] == WM_MBUTTONUP for e in evs_rel)
                assert real_ex.held_buttons_snapshot() == ()

                # (G) Multi-Notch Scroll Wheel (`scroll X Y 0 360`)!
                assert (await real_ex.execute(parse_action_line(f"scroll {cx1} {cy1} 0 360"), real_fr)).ok
                evs_wh = _snap_events()
                wheels = [e for e in evs_wh if e[1] == WM_MOUSEWHEEL]
                assert len(wheels) >= 2, f"Expected multi-notch WM_MOUSEWHEEL pulses, got {len(wheels)}"
                print(
                    f"[WIN32_REAL_WINDOW_TEST] PASS: verified real OS WM_* stream "
                    f"(drag_moves={len(drag_moves)}, stroke_mid_err={min_mid_dist:.1f}px, wheel_pulses={len(wheels)})"
                )

            try:
                asyncio.run(_run_real_os_mouse_suite())
            finally:
                active_os.release_held_inputs(real_ex)
                u32.PostMessageW(test_hwnd, WM_CLOSE, 0, 0)
                wt_thread.join(timeout=3.0)
                u32.SetCursorPos(orig_pt.x, orig_pt.y)

    # 12. Verify Intelligence Plugins:
    #     - `DesktopPerceptionPlugin`: tri-state Windows perception vs Linux silent 0-char degradation
    #     - `DesktopShortcutsPlugin`: `focus_window` / `paste` parsing (CJK, `<tag>`, DSML, wire round-trip, clipboard)
    #     - `ActionGuardPlugin`: 3-strike no-effect loop break (jittered coords), OS-focus non-pixel reset,
    #       held-mouse-button (`mouse_down` -> `move`) immunity, and 3-gate adaptive settle.
    import io
    from os_backend.base import DesktopStateSnapshot
    from plugins.desktop_perception import (
        DesktopPerceptionTracker,
        format_desktop_perception_block,
        format_desktop_perception_delta,
        inject_desktop_perception,
    )
    from skydive_agent.actions.parser import parse_action_line
    import skydive_agent.api.skydive_session as session_mod
    from skydive_agent.agent.runtime import SkyDiveRuntime
    from skydive_agent.context.memory import MemoryTurn, SharedKVCacheMemory32K, _compact_turn_snippet
    from skydive_agent.types import ActionCommand, ActionResult, ScreenFrame

    # 12a. Tri-state DesktopPerception formatting, Delta-only zero-bloat injection, & Linux silent fallback.
    assert format_desktop_perception_block(DesktopStateSnapshot()) == ""
    sample_turn = "[MODE: FAST_ACTION]\nGoal: test\nInspect the latest screenshot."
    dummy_fr = ScreenFrame(jpeg_bytes=b"x", width=1280, height=720, seq=1, display_id="1")
    assert inject_desktop_perception(sample_turn, dummy_fr, None, os_backend=linux_os) == sample_turn
    assert linux_os.focus_window("firefox") is None
    assert linux_os.paste_text_via_clipboard("hello") is None

    rich_snap = DesktopStateSnapshot(
        window_title="WeGame",
        process_name="WeGame.exe",
        window_rect=(100, 80, 1280, 800),
        is_elevated=True,
        focus_id=42,
        has_text_caret=None,  # Custom-rendered UI -> must NOT emit false "Focus: none"
        ime_mode="cjk",
        cursor_busy=False,
        open_windows=('"GitHub - Chrome" (chrome.exe)', '"设置" (SystemSettings.exe) [minimized]'),
    )
    rich_block = format_desktop_perception_block(rich_snap)
    assert '"WeGame" (WeGame.exe)' in rich_block and "[Elevated]" in rich_block
    assert "IME: CJK" in rich_block
    assert "Focus:" not in rich_block, f"Tri-state None leaked false Focus claim: {rich_block}"
    assert "Background windows:" in rich_block and "chrome.exe" in rich_block

    no_focus_snap = DesktopStateSnapshot(window_title="Desktop", has_text_caret=False, ime_mode="en")
    assert "Focus: none" in format_desktop_perception_block(no_focus_snap)

    # Verify Delta-only zero-bloat hygiene:
    # 1) Unchanged OS state (and pure background Z-order shuffles) -> 0 characters (0 Tokens)!
    reordered_bg_snap = DesktopStateSnapshot(
        window_title="WeGame",
        process_name="WeGame.exe",
        window_rect=(100, 80, 1280, 800),
        is_elevated=True,
        focus_id=42,
        has_text_caret=None,
        ime_mode="cjk",
        cursor_busy=False,
        open_windows=('"设置" (SystemSettings.exe) [minimized]', '"GitHub - Chrome" (chrome.exe)'),
    )
    assert format_desktop_perception_delta(rich_snap, rich_snap) == ""
    assert format_desktop_perception_delta(rich_snap, reordered_bg_snap) == ""

    # 2) Foreground <-> background swap (`focus_window "Chrome"`) -> emits ONLY `Foreground -> ...` without Bg spam!
    swapped_fg_snap = DesktopStateSnapshot(
        window_title="GitHub - Chrome",
        process_name="chrome.exe",
        window_rect=(40, 30, 1440, 900),
        is_elevated=False,
        focus_id=77,
        has_text_caret=None,
        ime_mode="en",
        cursor_busy=False,
        open_windows=('"WeGame" (WeGame.exe)', '"设置" (SystemSettings.exe) [minimized]'),
    )
    swap_delta = format_desktop_perception_delta(rich_snap, swapped_fg_snap)
    assert swap_delta.startswith("[OS Δ]"), swap_delta
    assert 'Foreground -> "GitHub - Chrome" (chrome.exe)' in swap_delta
    assert "IME -> EN" in swap_delta
    assert "Bg+" not in swap_delta and "Bg-" not in swap_delta and "Background windows" not in swap_delta, swap_delta

    # 3) Persistent busy cursor when nothing else changed -> tiny `[OS: cursor=busy]` abnormal tag (~5 tokens).
    busy_snap_1 = DesktopStateSnapshot(window_title="WeGame", process_name="WeGame.exe", cursor_busy=True)
    assert format_desktop_perception_delta(busy_snap_1, busy_snap_1) == "[OS: cursor=busy]"

    # 4) Multi-turn SharedKVCacheMemory32K sequence:
    #    Step 1 baseline (at tail, preserving 160-char `_compact_turn_snippet` summary!) ->
    #    Reflector & Step 2 unchanged (0 chars!) -> Step 3 delta -> Goal continuation stays delta ->
    #    Ephemeral preview -> commit byte-for-byte KV-cache safety -> Memory clear / compaction resets baseline!
    class _MutableSnapOS(hb.HostOSBackend):
        device_target = "windows"

        def __init__(self, snap: DesktopStateSnapshot) -> None:
            self.snap = snap

        def list_displays(self) -> list[dict[str, Any]]:
            return []

        def resolve_display(self, display_target: str) -> dict[str, Any]:
            return {}

        def capture_screen(self, *, max_edge: int, display_target: str) -> Any:
            return None

        def crop_roi_image(self, raw_image: Any, roi_bounds: tuple[int, int, int, int], *, max_edge: int) -> Any:
            return raw_image, (0, 0, 1, 1)

        def create_executor(self, **kwargs: Any) -> Any:
            return None

        def launch_detached(self, target: str) -> bool:
            return True

        def query_desktop_state(self) -> DesktopStateSnapshot:
            return self.snap

    mut_os = _MutableSnapOS(rich_snap)
    prev_b_ref = hb.DEFAULT_PLUGIN_MANAGER.active_bridge

    class _PerceptionStubBridge:
        os_backend = mut_os
        desktop_perception_enabled = True
        goal_text = ""
        goal_state = ""
        session = None

    hb.DEFAULT_PLUGIN_MANAGER.active_bridge = _PerceptionStubBridge()
    try:
        mem_delta = SharedKVCacheMemory32K("system prompt")
        step1_raw = (
            "[MODE: FAST_ACTION]\n"
            "Timestamp: 12:00:00\n"
            "New user request (text): 打开英雄联盟并进入训练模式练习连招与补刀细节\n"
            "Screenshot resolution: 1280x720 px (use exact pixel coordinates: X in 0..1280, Y in 0..720).\n"
            "Step: 1/160\n"
            "Emit the next GUI action line(s)."
        )
        mem_delta.append_user(step1_raw, frame=dummy_fr)
        t1_txt = mem_delta._turns[-1].text
        assert "[OS Desktop State]" in t1_txt and t1_txt.rstrip().endswith("[minimized]"), t1_txt
        # Tail placement must NOT crowd out User Request from `_compact_turn_snippet`'s 160-char archive summary!
        compacted_s1 = _compact_turn_snippet(MemoryTurn(role="user", text=t1_txt, frame=dummy_fr))
        assert "打开英雄联盟并进入训练模式练习连招与补刀细节" in compacted_s1 and "[OS Desktop State]" not in compacted_s1, compacted_s1
        mem_delta.append_assistant("click 500 320")

        # Immediately-following Slow Reflector turn with unchanged OS state -> 0 OS tokens injected!
        reflect_raw = (
            "[MODE: LOW_THINK_REFLECT]\n"
            "Goal: 打开英雄联盟\n"
            "Actions executed:\n- [12:00:01] click 500 320 -> ok\n"
            "Critically verify from the screenshot whether the ENTIRE goal is truly achieved."
        )
        mem_delta.append_user(reflect_raw, frame=dummy_fr)
        assert "[OS Desktop State]" not in mem_delta._turns[-1].text
        assert "[OS Δ]" not in mem_delta._turns[-1].text
        mem_delta.append_assistant('{"task_completed": false, "should_continue": true, "next_action_plan": "click 600 400"}')

        # Step 2 Fast turn with unchanged OS state -> 0 OS tokens injected!
        step2_raw = "[MODE: FAST_ACTION]\nGoal: 打开英雄联盟\nStep: 2/160\nInspect the latest screenshot."
        mem_delta.append_user(step2_raw, frame=dummy_fr)
        t2_txt = mem_delta._turns[-1].text
        assert "[OS Desktop State]" not in t2_txt and "[OS Δ]" not in t2_txt and "[OS: " not in t2_txt, t2_txt
        mem_delta.append_assistant("click 600 400")

        # Step 3 Fast turn where OS window & IME changed -> compact single-line `[OS Δ]` only!
        mut_os.snap = swapped_fg_snap
        mem_delta.append_user(step2_raw.replace("Step: 2/160", "Step: 3/160"), frame=dummy_fr)
        t3_txt = mem_delta._turns[-1].text
        assert "[OS Desktop State]" not in t3_txt and "[OS Δ]" in t3_txt, t3_txt
        assert 'Foreground -> "GitHub - Chrome" (chrome.exe)' in t3_txt and "Background windows:" not in t3_txt
        mem_delta.append_assistant("paste \"hello\"")

        # Goal Mode auto-continuation round (`[PERSISTENT GOAL CONTINUATION`) must stay Delta-only (0 tokens when unchanged)!
        goal_cont_raw = (
            "[MODE: FAST_ACTION]\n"
            "New user request (text): [PERSISTENT GOAL CONTINUATION — Round 2]\nOverall Goal: 打开英雄联盟\n"
            "Step: 1/160\n"
            "Emit the next GUI action line(s)."
        )
        mem_delta.append_user(goal_cont_raw, frame=dummy_fr)
        assert "[OS Desktop State]" not in mem_delta._turns[-1].text and "[OS Δ]" not in mem_delta._turns[-1].text
        mem_delta.append_assistant("click 610 410")

        # Ephemeral `early_partial` preview followed by commit preserves 100% byte-identical prompt text
        # even if the OS window changed while executing the speculative action!
        mem_delta.clear()
        mut_os.snap = rich_snap
        ephem_raw = "[MODE: FAST_ACTION]\nTrigger: partial_speech\nStep: 1/160\nEmit the next GUI action line(s)."
        ephem_msgs = mem_delta.messages_with_ephemeral_user(ephem_raw, frame=dummy_fr)
        ephem_seen_text = ephem_msgs[-1]["content"][0]["text"]
        assert "[OS Desktop State]" in ephem_seen_text
        mut_os.snap = swapped_fg_snap  # OS changes mid-action before `_commit_ephemeral_user()` runs
        mem_delta.append_user(ephem_raw, frame=dummy_fr)
        assert mem_delta._turns[-1].text == ephem_seen_text, (
            "KV-cache prefix mismatch between ephemeral preview and committed turn!"
        )
    finally:
        hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_b_ref

    # 12b. DesktopShortcuts (`focus_window` / `paste`) parser, DSML, `<tag>` safety, & clipboard execution.
    fw_cmd = parse_action_line('focus_window "WeGame"')
    assert fw_cmd is not None and fw_cmd.verb == "focus_window" and fw_cmd.args == {"query": "WeGame"}
    paste_cmd = parse_action_line('paste "你好 <std::vector<int>> & line1\\nline2"')
    assert paste_cmd is not None and paste_cmd.verb == "paste"
    assert paste_cmd.args["text"] == "你好 <std::vector<int>> & line1\nline2"
    dsml_paste = parse_action_line(
        '<|DSML|invoke name="paste"><|DSML|parameter name="text">班德尔城 <1区></|DSML|parameter></|DSML|invoke>'
    )
    assert dsml_paste is not None and dsml_paste.verb == "paste" and dsml_paste.args["text"] == "班德尔城 <1区>"
    wire_p, _ = session_mod.translate_command_to_skydive(paste_cmd, dummy_fr, coord_space="pixel")
    assert wire_p is not None and parse_action_line(wire_p).args["text"] == paste_cmd.args["text"]

    # Regression: Windows backslash path & single-pass escape decoding in `paste`
    win_path_cmd = parse_action_line(r'paste "C:\Users\Admin\temp\new"')
    assert win_path_cmd is not None and win_path_cmd.verb == "paste"
    assert win_path_cmd.args["text"] == r"C:\Users\Admin\temp\new", win_path_cmd.args["text"]
    unc_path_cmd = parse_action_line(r'paste "\\server\share\temp\new"')
    assert unc_path_cmd is not None and unc_path_cmd.args["text"] == r"\\server\share\temp\new"
    single_pass_cmd = parse_action_line(r"paste 'foo\\nbar\nbaz'")
    assert single_pass_cmd is not None and single_pass_cmd.args["text"] == "foo\\nbar\nbaz", repr(single_pass_cmd.args["text"])

    if sys.platform == "win32":
        import ctypes as _ct
        import ctypes.wintypes as _wt

        _clip_u32 = _ct.WinDLL("user32", use_last_error=True)
        _clip_k32 = _ct.WinDLL("kernel32", use_last_error=True)
        _clip_u32.OpenClipboard.argtypes = [_wt.HWND]
        _clip_u32.OpenClipboard.restype = _wt.BOOL
        _clip_u32.CloseClipboard.argtypes = []
        _clip_u32.CloseClipboard.restype = _wt.BOOL
        _clip_u32.EmptyClipboard.argtypes = []
        _clip_u32.EmptyClipboard.restype = _wt.BOOL
        _clip_u32.IsClipboardFormatAvailable.argtypes = [_wt.UINT]
        _clip_u32.IsClipboardFormatAvailable.restype = _wt.BOOL
        _clip_u32.GetClipboardData.argtypes = [_wt.UINT]
        _clip_u32.GetClipboardData.restype = _wt.HANDLE
        _clip_k32.GlobalLock.argtypes = [_wt.HGLOBAL]
        _clip_k32.GlobalLock.restype = _wt.LPVOID
        _clip_k32.GlobalUnlock.argtypes = [_wt.HGLOBAL]
        _clip_k32.GlobalUnlock.restype = _wt.BOOL

        orig_clip_text: str | None = None
        had_orig_clip_text = False
        if _clip_u32.OpenClipboard(None):
            try:
                if _clip_u32.IsClipboardFormatAvailable(13):  # CF_UNICODETEXT
                    hdata = _clip_u32.GetClipboardData(13)
                    if hdata:
                        ptr = _clip_k32.GlobalLock(hdata)
                        if ptr:
                            try:
                                orig_clip_text = _ct.wstring_at(ptr)
                                had_orig_clip_text = True
                            finally:
                                _clip_k32.GlobalUnlock(hdata)
            finally:
                _clip_u32.CloseClipboard()
        try:
            test_clip_str = "Playfast剪贴板直粘测试_2026_<OK>"
            assert active_os.paste_text_via_clipboard(test_clip_str) is True
        finally:
            if had_orig_clip_text and orig_clip_text is not None:
                active_os.paste_text_via_clipboard(orig_clip_text)
            elif _clip_u32.OpenClipboard(None):
                try:
                    _clip_u32.EmptyClipboard()
                finally:
                    _clip_u32.CloseClipboard()

    # 12c. ActionGuard: 3-strike jittered-click break, OS-focus non-pixel reset, & held-mouse immunity.
    def _make_jpeg_frame(color: tuple[int, int, int], seq: int) -> ScreenFrame:
        im = Image.new("RGB", (320, 180), color=color)
        buf = io.BytesIO()
        im.save(buf, format="JPEG", quality=75)
        return ScreenFrame(
            jpeg_bytes=buf.getvalue(),
            width=320,
            height=180,
            seq=seq,
            ts=time.time(),
            display_bounds=(0, 0, 320, 180),
            display_id="1",
        )

    async def _run_action_guard_suite() -> None:
        from plugins.action_guard import compute_frame_diff_report

        class _ControlledOSBackend(hb.HostOSBackend):
            device_target = "windows"

            def __init__(self) -> None:
                self.snap = DesktopStateSnapshot(window_title="App", focus_id=10, has_text_caret=False)
                self.held = False
                self.released_calls = 0

            def list_displays(self) -> list[dict[str, Any]]:
                return [{"id": 1, "left": 0, "top": 0, "width": 320, "height": 180, "primary": True}]

            def resolve_display(self, display_target: str) -> dict[str, Any]:
                return self.list_displays()[0]

            def capture_screen(self, *, max_edge: int, display_target: str) -> Any:
                return None

            def crop_roi_image(self, raw_image: Any, roi_bounds: tuple[int, int, int, int], *, max_edge: int) -> Any:
                return raw_image, (0, 0, 320, 180)

            def create_executor(self, **kwargs: Any) -> Any:
                return None

            def launch_detached(self, target: str) -> bool:
                return True

            def query_desktop_state(self) -> DesktopStateSnapshot:
                return self.snap

            def is_cursor_busy(self) -> bool | None:
                return self.snap.cursor_busy

            def has_held_inputs(self, executor: Any) -> bool:
                return self.held

            def release_held_inputs(self, executor: Any) -> int:
                if self.held:
                    self.held = False
                    self.released_calls += 1
                    return 1
                return 0

        fake_os = _ControlledOSBackend()
        prev_active_bridge = hb.DEFAULT_PLUGIN_MANAGER.active_bridge

        class _StubBridge:
            os_backend = fake_os
            no_effect_max_streak = 3
            adaptive_settle_enabled = False
            desktop_perception_enabled = True
            goal_text = ""
            goal_state = ""
            executor = object()
            session = None

        stub_bridge = _StubBridge()
        hb.DEFAULT_PLUGIN_MANAGER.active_bridge = stub_bridge

        try:
            with tempfile.TemporaryDirectory(prefix="pf_aguard_") as ag_dir:
                cfg = AppConfig()
                cfg.agent.dry_run = False
                cfg.agent.auto_capture_screen = False
                cfg.agent.fast_burst_max_steps = 12
                cfg.agent.post_action_settle_ms = 0
                cfg.agent.coord_space = "pixel"
                cfg.context.runs_dir = ag_dir
                cfg.context.persistent_desktop_memory = False
                cfg.context.restore_recent_memory = False

                current_screen = _make_jpeg_frame((36, 40, 48), 1)
                seq_box = [1]
                exec_hooks: list[Any] = []

                class _FastStubExecutor:
                    async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> ActionResult:
                        if exec_hooks:
                            exec_hooks[0](cmd)
                        return ActionResult(command=cmd, ok=True, elapsed_ms=1.0)

                def _fresh_provider(next_seq: int) -> ScreenFrame:
                    seq_box[0] = next_seq
                    return ScreenFrame(
                        jpeg_bytes=current_screen.jpeg_bytes,
                        width=current_screen.width,
                        height=current_screen.height,
                        seq=next_seq,
                        ts=time.time() + 0.001,
                        display_bounds=current_screen.display_bounds,
                        display_id="1",
                    )

                rt = SkyDiveRuntime(
                    cfg,
                    executor=_FastStubExecutor(),
                    frame_provider=_fresh_provider,
                    fresh_frame_provider=_fresh_provider,
                )
                rt._store_captured_frame(current_screen, "init")

                # Case A: 3 jittered clicks (`click 150 90`, `click 153 92`, `click 148 89`) with 0 pixel & 0 OS change
                # -> must NOT stop at step 1 or 2, MUST break burst immediately at step 3 (instead of step 12)
                #    and deliver `[3-Strike No-Effect Guard]` to Reflector!
                captured_reflect_prompts: list[str] = []
                captured_fast_prompts: list[str] = []

                class _ThreeStrikeLLM:
                    def __init__(self) -> None:
                        self.fast_calls = 0
                        self.reflect_calls = 0
                        self.last_usage = {"prompt_tokens": 80, "completion_tokens": 8}
                        self.last_ttft_ms = 5.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.fast_calls += 1
                        last_u = str(messages[-1].get("content"))
                        captured_fast_prompts.append(last_u)
                        coords = [(150, 90), (153, 92), (148, 89), (160, 95)]
                        if self.reflect_calls == 0:
                            cx, cy = coords[min(self.fast_calls - 1, 3)]
                            yield f"click {cx} {cy}\n"
                        else:
                            yield 'done "recovered via double_click plan"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        self.reflect_calls += 1
                        captured_reflect_prompts.append(str(messages[-1].get("content")))
                        if self.reflect_calls == 1:
                            body = '{"task_completed": false, "should_continue": true, "next_action_plan": "conclude"}'
                        else:
                            body = '{"task_completed": true, "should_continue": false, "next_action_plan": ""}'
                        return LLMCallResult(content=body, reasoning_content="", ttft_ms=4.0, elapsed_ms=8.0, usage={})

                    async def aclose(self) -> None:
                        return None

                llm_a = _ThreeStrikeLLM()
                rt.llm = llm_a
                rt.reflector.llm = llm_a
                res_a = await rt.submit_text("打开桌面图标", wait=True)
                assert res_a["status"] == "completed"
                assert llm_a.fast_calls == 4, (
                    f"Expected exactly 3 no-effect fast steps before reflection + 1 post-reflect step (=4), got {llm_a.fast_calls}"
                )
                assert "no-effect streak: 1/3" in captured_fast_prompts[1], captured_fast_prompts[1]
                assert "no-effect streak: 2/3" in captured_fast_prompts[2], captured_fast_prompts[2]
                assert "[3-Strike No-Effect Guard]" in captured_reflect_prompts[0], captured_reflect_prompts[0]
                assert rt.cfg.agent.fast_burst_max_steps == 12, "fast_burst_max_steps was not restored after 3-strike break!"

                # Case B: OS focus/caret transition resets streak even when pixel diff is 0%,
                # AND held mouse button (`mouse_down` -> `move`) never triggers a strike!
                class _FocusAndHoldLLM:
                    def __init__(self) -> None:
                        self.turn = 0
                        self.fast_prompts: list[str] = []
                        self.reflect_notes: list[str] = []
                        self.last_usage = {"prompt_tokens": 80, "completion_tokens": 8}
                        self.last_ttft_ms = 5.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.turn += 1
                        self.fast_prompts.append(str(messages[-1].get("content")))
                        if self.turn == 1:
                            yield "click 100 60\n"  # no effect (1/3)
                        elif self.turn == 2:
                            yield "click 102 61\n"  # no effect (2/3)
                        elif self.turn == 3:
                            yield "click 200 80\n"  # focuses empty input box (0% pixel diff, OS focus changes -> resets to 0/3!)
                        elif self.turn == 4:
                            yield "mouse_down 90 90\n"
                        elif self.turn == 5:
                            yield "move 130 95\n"
                        elif self.turn == 6:
                            yield "move 175 100\n"
                        elif self.turn == 7:
                            fake_os.held = False
                            yield "click 110 70\n"  # no effect (only 1/3 after focus reset, NOT 3/3!)
                        else:
                            yield 'done "finished"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        self.reflect_notes.append(str(messages[-1].get("content")))
                        return LLMCallResult(
                            content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                            reasoning_content="",
                            ttft_ms=4.0,
                            elapsed_ms=8.0,
                            usage={},
                        )

                    async def aclose(self) -> None:
                        return None

                def _on_exec(cmd: ActionCommand) -> None:
                    if cmd.verb == "click" and cmd.args.get("x") == 200:
                        fake_os.snap = DesktopStateSnapshot(window_title="App", focus_id=99, has_text_caret=True)
                    elif cmd.verb == "mouse_down":
                        fake_os.held = True

                exec_hooks.append(_on_exec)
                llm_b = _FocusAndHoldLLM()
                rt.llm = llm_b
                rt.reflector.llm = llm_b
                res_b = await rt.submit_text("聚焦输入框并拖拽预览", wait=True)
                assert res_b["status"] == "completed"
                assert llm_b.turn == 8, f"Premature 3-strike interruption occurred during focus/hold sequence: turn={llm_b.turn}"
                assert all("[3-Strike No-Effect Guard]" not in n for n in llm_b.reflect_notes)
                # Effective turn 3 (OS focus update) MUST inject 0 `[Action Feedback]` tokens into turn 4's fast prompt!
                assert "[Action Feedback]" not in llm_b.fast_prompts[3], (
                    f"Effective step polluted fast memory with Action Feedback: {llm_b.fast_prompts[3]}"
                )

                # Case C: 3-Gate Adaptive Settle —
                #   C1: Localized minor UI response (<1.5% diff) releases immediately at ~100ms (<170ms),
                #       injects ZERO `[Action Feedback]` tokens into fast memory, while delivering `[Screen Diff]` to Reflector!
                #   C2: Multi-stage UI animation (without `cursor_busy`) waits for inter-frame stability instead of
                #       capturing a half-open 100ms transition frame, AND writes ONLY 1 settled frame to `frames/` on disk!
                #   C3: Gate 3 `cursor_busy=True` delays release until loading completes & stabilizes, with 1 disk frame!
                stub_bridge.adaptive_settle_enabled = True

                def _make_localized_button_frame(seq: int) -> ScreenFrame:
                    im = Image.new("RGB", (320, 180), color=(36, 40, 48))
                    for py in range(76, 86):
                        for px in range(114, 128):
                            im.putpixel((px, py), (80, 220, 160))
                    buf = io.BytesIO()
                    im.save(buf, format="JPEG", quality=82)
                    return ScreenFrame(
                        jpeg_bytes=buf.getvalue(),
                        width=320,
                        height=180,
                        seq=seq,
                        ts=time.time(),
                        display_bounds=(0, 0, 320, 180),
                        display_id="1",
                    )

                minor_btn_screen = _make_localized_button_frame(2)

                class _SingleClickLLM:
                    def __init__(self) -> None:
                        self.step_n = 0
                        self.fast_prompts: list[str] = []
                        self.fast_image_urls: list[str] = []
                        self.reflect_prompts: list[str] = []
                        self.last_usage = {"prompt_tokens": 60, "completion_tokens": 8}
                        self.last_ttft_ms = 3.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.step_n += 1
                        content = messages[-1].get("content")
                        self.fast_prompts.append(str(content))
                        if isinstance(content, list):
                            imgs = [
                                str(part.get("image_url", {}).get("url", ""))
                                for part in content
                                if isinstance(part, dict) and part.get("type") == "image_url"
                            ]
                            self.fast_image_urls.append(imgs[-1] if imgs else "")
                        if self.step_n == 1:
                            yield "click 120 80\n"
                        else:
                            yield 'done "ok"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        self.reflect_prompts.append(str(messages[-1].get("content")))
                        return LLMCallResult(
                            content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                            reasoning_content="",
                            ttft_ms=3.0,
                            elapsed_ms=5.0,
                            usage={},
                        )

                    async def aclose(self) -> None:
                        return None

                exec_hooks.clear()

                def _instant_minor_change(_cmd: ActionCommand) -> None:
                    nonlocal current_screen
                    current_screen = minor_btn_screen
                    fake_os.snap = DesktopStateSnapshot(window_title="App", focus_id=10, cursor_busy=False)

                exec_hooks.append(_instant_minor_change)
                rt._store_captured_frame(_make_jpeg_frame((36, 40, 48), 10), "reset_c1")
                current_screen = _make_jpeg_frame((36, 40, 48), 10)
                llm_c1 = _SingleClickLLM()
                rt.llm = llm_c1
                rt.reflector.llm = llm_c1
                t_c0 = time.perf_counter()
                await rt.submit_text("点击快速按钮", wait=True)
                fast_elapsed_ms = (time.perf_counter() - t_c0) * 1000.0
                assert fast_elapsed_ms < 195.0, f"Gate 2 localized UI settle should release <195ms, took {fast_elapsed_ms:.1f}ms"
                assert "[Action Feedback]" not in llm_c1.fast_prompts[1], (
                    f"Normal effective click should NOT inject [Action Feedback] into fast memory: {llm_c1.fast_prompts[1]}"
                )
                assert "[Screen Diff]" in llm_c1.reflect_prompts[0], (
                    f"Reflector should still receive [Screen Diff] changed region: {llm_c1.reflect_prompts[0]}"
                )

                # C2: Multi-stage UI expand animation (cursor_busy=False throughout!) -> must NOT capture the 100ms
                # half-open animation frame, MUST wait until consecutive frames stabilize on `settled_modal_fr`,
                # AND must write ONLY 1 `after_step_1` file to `frames/` on disk!
                exec_hooks.clear()
                half_anim_fr = _make_jpeg_frame((95, 90, 140), 15)
                mid_anim_fr = _make_jpeg_frame((160, 155, 195), 16)
                settled_modal_fr = _make_jpeg_frame((232, 238, 248), 17)

                def _staged_modal_animation(_cmd: ActionCommand) -> None:
                    nonlocal current_screen
                    fake_os.snap = DesktopStateSnapshot(window_title="App", focus_id=10, cursor_busy=False)
                    current_screen = half_anim_fr  # t=0..135ms: half-open modal (100% diff vs pre-frame!)

                    async def _advance_anim() -> None:
                        nonlocal current_screen
                        await asyncio.sleep(0.135)
                        current_screen = mid_anim_fr  # t=135..220ms: 80%-open modal (still moving!)
                        await asyncio.sleep(0.085)
                        current_screen = settled_modal_fr  # t=220ms+: fully rendered & stable modal!

                    asyncio.create_task(_advance_anim())

                exec_hooks.append(_staged_modal_animation)
                frames_dir = Path(rt.history.frames_dir)
                before_after_step_files = set(frames_dir.glob("*after_step_1*"))
                rt._store_captured_frame(_make_jpeg_frame((36, 40, 48), 14), "reset_c_anim")
                current_screen = _make_jpeg_frame((36, 40, 48), 14)
                llm_c_anim = _SingleClickLLM()
                rt.llm = llm_c_anim
                rt.reflector.llm = llm_c_anim
                t_anim0 = time.perf_counter()
                await rt.submit_text("打开带展开动画的弹窗", wait=True)
                anim_elapsed_ms = (time.perf_counter() - t_anim0) * 1000.0
                assert anim_elapsed_ms >= 230.0, (
                    f"Gate 2 released mid-animation too early ({anim_elapsed_ms:.1f}ms) instead of waiting for frame-to-frame settle!"
                )
                assert rt._latest_frame is not None
                settled_check = compute_frame_diff_report(settled_modal_fr, rt._latest_frame)
                assert settled_check.valid and settled_check.global_ratio < 0.01, (
                    f"Final captured frame did not match settled modal (diff={settled_check.global_ratio:.3f})!"
                )
                new_after_step_files = set(frames_dir.glob("*after_step_1*")) - before_after_step_files
                assert len(new_after_step_files) == 1, (
                    f"Expected exactly 1 final settled disk frame for after_step_1, got {len(new_after_step_files)}: {new_after_step_files}"
                )

                # C3: Gate 3 cursor_busy=True delays release until background loading flips screen & clears busy cursor,
                # also writing ONLY 1 final settled disk frame!
                exec_hooks.clear()
                before_busy_files = set(frames_dir.glob("*after_step_1*"))

                def _delayed_busy_load(_cmd: ActionCommand) -> None:
                    fake_os.snap = DesktopStateSnapshot(window_title="App", focus_id=10, cursor_busy=True)

                    async def _finish_load() -> None:
                        nonlocal current_screen
                        await asyncio.sleep(0.22)
                        current_screen = _make_jpeg_frame((80, 210, 140), 20)
                        fake_os.snap = DesktopStateSnapshot(window_title="LoadedApp", focus_id=12, cursor_busy=False)

                    asyncio.create_task(_finish_load())

                exec_hooks.append(_delayed_busy_load)
                rt._store_captured_frame(_make_jpeg_frame((36, 40, 48), 19), "reset_c2")
                current_screen = _make_jpeg_frame((36, 40, 48), 19)
                llm_c2 = _SingleClickLLM()
                rt.llm = llm_c2
                rt.reflector.llm = llm_c2
                t_c1 = time.perf_counter()
                await rt.submit_text("点击加载页面", wait=True)
                busy_elapsed_ms = (time.perf_counter() - t_c1) * 1000.0
                assert busy_elapsed_ms >= 300.0, f"Gate 3 busy cursor did not extend settle: {busy_elapsed_ms:.1f}ms"
                new_busy_files = set(frames_dir.glob("*after_step_1*")) - before_busy_files
                assert len(new_busy_files) == 1, (
                    f"Expected 1 disk frame during Gate 3 busy settle, got {len(new_busy_files)}"
                )
        finally:
            hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_active_bridge

    asyncio.run(_run_action_guard_suite())

    # 13. Local desktop Playfast self-protection (--protect-self) with ZERO prompt edits
    from os_backend.windows import (
        PlayfastSelfProtectionError,
        WindowsHostOSBackend,
        _is_playfast_proc_name,
        _is_playfast_target_query,
        create_playfast_windows_executor,
    )
    from plugins.desktop_shortcuts import DesktopShortcutsPlugin
    from plugins.win_desktop import WinDesktopPlugin
    import skydive_agent.agent.prompts as prompts_mod

    prompt_before_protect = prompts_mod._SYSTEM_PROMPT_TEMPLATE
    bridge_prot_check = hb.HostBridge(upstream, _FakeWriter(), protect_self=True, os_backend=WindowsHostOSBackend())
    assert bridge_prot_check.protect_self is True
    assert bridge_prot_check.os_backend.protect_self is True
    assert prompts_mod._SYSTEM_PROMPT_TEMPLATE == prompt_before_protect, "protect_self must NOT modify system prompt"
    assert _is_playfast_proc_name("playfast.exe")
    assert _is_playfast_proc_name("Playfast.EXE")
    assert not _is_playfast_proc_name("notepad.exe")
    assert _is_playfast_target_query("playfast")
    assert _is_playfast_target_query("C:\\Program Files\\playfast\\playfast.exe")
    assert not _is_playfast_target_query("chrome.exe")

    win_os_prot = WindowsHostOSBackend()
    win_os_prot.protect_self = True
    assert win_os_prot.focus_window("playfast") is False
    assert win_os_prot.focus_window("playfast.exe") is False

    # Regression: `--protect-self` blocks `*DOWN` on Playfast windows, but NEVER blocks pure `*UP` release events!
    if sys.platform == "win32":
        import os_backend.windows as _win_mod_p
        from skydive_agent.actions.windows_executor import (
            MOUSEEVENTF_LEFTDOWN,
            MOUSEEVENTF_LEFTUP,
            MOUSEEVENTF_RIGHTUP,
            MOUSEEVENTF_MIDDLEUP,
        )

        prot_sent_flags: list[int] = []

        class _ProtProxy:
            def send_inputs(self, batch: list[Any]) -> None:
                for it in batch:
                    prot_sent_flags.append(int(it.u.mi.dwFlags))

        orig_pt_check = _win_mod_p.is_point_on_playfast_window
        orig_cur_pos = _win_mod_p.read_os_cursor_pos
        _win_mod_p.is_point_on_playfast_window = lambda x, y: True
        _win_mod_p.read_os_cursor_pos = lambda: (500, 500)
        try:
            prot_ex = create_playfast_windows_executor(
                input_proxy=_ProtProxy(),
                display_target="1",
                protect_self=True,
            )
            try:
                prot_ex._dispatch_raw([prot_ex._mouse_input(MOUSEEVENTF_LEFTDOWN)])
                raise AssertionError("Expected PlayfastSelfProtectionError on MOUSEEVENTF_LEFTDOWN")
            except PlayfastSelfProtectionError:
                pass
            prot_ex._mark_held("left")
            prot_ex._mark_held("right")
            released_n = prot_ex.release_all_held_buttons()
            assert released_n == 2, f"Expected 2 held buttons released under protect_self, got {released_n}"
            assert prot_ex.held_buttons_snapshot() == ()
            assert MOUSEEVENTF_LEFTUP in prot_sent_flags and MOUSEEVENTF_RIGHTUP in prot_sent_flags
            prot_ex._dispatch_raw([prot_ex._mouse_input(MOUSEEVENTF_MIDDLEUP)])
            assert MOUSEEVENTF_MIDDLEUP in prot_sent_flags
        finally:
            _win_mod_p.is_point_on_playfast_window = orig_pt_check
            _win_mod_p.read_os_cursor_pos = orig_cur_pos

    # Regression: `LinuxHostOSBackend.capture_screen` wraps `capture_linux_screen` into `.rgb`/`.encode` object,
    # and `FallbackPosixHostOSBackend` does not blindly import `linux_executor`.
    import skydive_agent.actions.linux_executor as lin_exec_mod
    from os_backend.linux import FallbackPosixHostOSBackend

    orig_cap_lin = lin_exec_mod.capture_linux_screen
    lin_capture_calls: list[dict[str, Any]] = []

    def _mock_capture_linux_screen(
        *,
        max_edge: int = 1280,
        jpeg_quality: int = 65,
        seq: int = 0,
        display_target: str = "auto",
    ) -> ScreenFrame:
        lin_capture_calls.append({"max_edge": max_edge, "jpeg_quality": jpeg_quality, "display_target": display_target})
        return _make_jpeg_frame((60, 120, 180), seq)

    lin_exec_mod.capture_linux_screen = _mock_capture_linux_screen
    try:
        lin_img = linux_os.capture_screen(max_edge=0, display_target="1")
        assert lin_capture_calls[-1]["max_edge"] > 0, "max_edge=0 must not pass 0 to capture_linux_screen!"
        assert hasattr(lin_img, "rgb") and lin_img.rgb.size == (320, 180)
        assert lin_img.display_bounds == (0, 0, 320, 180)
        assert lin_img.display_id == "1"
        enc_fr = lin_img.encode(jpeg_quality=75, seq=7)
        assert enc_fr.seq == 7 and enc_fr.width == 320 and enc_fr.height == 180 and len(enc_fr.jpeg_bytes) > 64

        fb_posix = FallbackPosixHostOSBackend("freebsd")
        try:
            fb_posix.capture_screen(max_edge=1280, display_target="auto")
            raise AssertionError("Expected FallbackPosixHostOSBackend on non-darwin to raise NotImplementedError")
        except NotImplementedError:
            pass
    finally:
        lin_exec_mod.capture_linux_screen = orig_cap_lin

    # Verify HostInputProxy maps Win32 ERROR_WRITE_PROTECT (19) to clear self-protection error
    class _CaptureWriter:
        def __init__(self) -> None:
            self.frames: list[tuple[int, bytes]] = []

        def send(self, kind: int, payload: bytes) -> None:
            self.frames.append((kind, payload))

    fake_writer_prot = _CaptureWriter()
    proxy_prot = hb.HostInputProxy(fake_writer_prot)

    def _reply_write_protect() -> None:
        while not fake_writer_prot.frames:
            time.sleep(0.002)
        _, raw_p = fake_writer_prot.frames[0]
        req_id, _ = hb.HOST_INPUT_HEADER.unpack(raw_p[: hb.HOST_INPUT_HEADER.size])
        proxy_prot.on_result(hb.HOST_INPUT_RESULT.pack(req_id, 0, 19))

    t_prot = threading.Thread(target=_reply_write_protect, daemon=True)
    t_prot.start()
    try:
        stub_ki = type("_KI", (), {"wVk": 0x41, "wScan": 0, "dwFlags": 0})()
        stub_u = type("_U", (), {"ki": stub_ki})()
        stub_in = type("_IN", (), {"type": 1, "u": stub_u})()
        try:
            proxy_prot.send_inputs([stub_in], timeout=2.0)
            raise AssertionError("Expected HostInputProxy to raise on ERROR_WRITE_PROTECT")
        except RuntimeError as exc:
            assert "self-protection" in str(exc).lower()
    finally:
        t_prot.join(timeout=2.0)
        proxy_prot.close()

    # Verify DesktopShortcutsPlugin blocks paste when foreground is protected
    class _ProtectedOsStub:
        protect_self = True

        def is_foreground_protected(self) -> bool:
            return True

    async def _test_protected_paste() -> None:
        plugin = DesktopShortcutsPlugin()
        stub_bridge = type("_B", (), {"os_backend": _ProtectedOsStub(), "executor": None})()
        handled, ok_p, err_p = await plugin.on_wire_command(
            stub_bridge, ActionCommand(verb="paste", args={"text": "secret"}, raw='paste "secret"'), {}
        )
        assert handled and (not ok_p) and err_p == "playfast_self_protected"

        # Distinguish "found window but cannot focus (e.g. elevated)" from "window_not_found"
        class _FocusFailOsStub:
            def release_held_inputs(self, executor: Any) -> int:
                return 0

            def focus_window_status(self, query: str) -> tuple[bool | None, str | None]:
                return False, f"window_focus_failed:{query} (elevated)"

        stub_focus_bridge = type("_FB", (), {"os_backend": _FocusFailOsStub(), "executor": None})()
        h_fw, ok_fw, err_fw = await plugin.on_wire_command(
            stub_focus_bridge,
            ActionCommand(verb="focus_window", args={"query": "AdminApp"}, raw='focus_window "AdminApp"'),
            {},
        )
        assert h_fw and (not ok_fw) and err_fw is not None and err_fw.startswith("window_focus_failed:"), err_fw

    asyncio.run(_test_protected_paste())

    # Verify native Esc / Esc x2 works automatically in local mode (protect_self=True) even when remote_esc_stop=False
    esc_events: list[bool] = []
    stub_sess = type("_S", (), {"_on_global_esc": staticmethod(lambda dbl: esc_events.append(bool(dbl)))})()
    stub_plugins = type("_PM", (), {"get": staticmethod(lambda _k: None)})()
    local_bridge_stub = type(
        "_LB", (), {"protect_self": True, "remote_esc_stop": False, "plugins": stub_plugins, "os_backend": win_os_prot, "executor": None}
    )()
    WinDesktopPlugin().on_bridge_session_ready(local_bridge_stub, stub_sess)
    stub_sess._on_global_esc(False)
    stub_sess._on_global_esc(True)
    assert esc_events == [False, True], f"Local mode must pass through native Esc/Esc x2: {esc_events}"

    # 14. Heterogeneous Dual-Brain Router (`DualBrainPlugin`) & Self-Evolving Playbook (`PlaybookPlugin`)
    from plugins.dual_brain import (
        DualBrainPlugin,
        DualBrainRouterLLM,
        invoke_isolated_json_llm,
        normalize_slow_reasoning_effort,
    )
    from plugins.playbook import (
        PlaybookPlugin,
        PlaybookStore,
        _fallback_scope_for_remember,
        consolidate_topic_cluster_async,
        contains_pixel_coordinates,
        extract_referenced_paths,
    )

    assert normalize_slow_reasoning_effort("HIGH") == "high"
    assert normalize_slow_reasoning_effort("off") == "disabled"
    assert normalize_slow_reasoning_effort("") == "low"

    async def _run_dual_brain_and_playbook_suite() -> None:
        # 14a. DualBrainRouterLLM: independent Fast vs Slow routing, reasoning effort propagation,
        #      Realtime auto-collapse, and secret wiping on disconnect.
        from skydive_agent.config import LLMConfig

        class _MockEndpointLLM:
            def __init__(self, cfg_obj: Any, tag: str) -> None:
                self.cfg = cfg_obj
                self.tag = tag
                self.fast_hits = 0
                self.slow_hits = 0
                self.seen_efforts: list[str] = []
                self.last_usage = {"prompt_tokens": 42, "completion_tokens": 6}
                self.last_ttft_ms = 7.5

            def for_session(self, sid: str) -> "_MockEndpointLLM":
                return self

            async def prefill_cache(self, messages: list[dict[str, Any]]) -> float:
                self.prefill_hits = getattr(self, "prefill_hits", 0) + 1
                return 11.5 if self.tag == "fast" else 22.0

            async def detect_max_model_len(self) -> int | None:
                return 65536 if self.tag == "fast" else 32768

            async def release_remote_session(self) -> None:
                self.released = getattr(self, "released", 0) + 1

            async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                self.fast_hits += 1
                yield 'done "fast_ok"\n'

            async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                self.slow_hits += 1
                self.seen_efforts.append(str(self.cfg.reflect_reasoning_effort))
                return LLMCallResult(
                    content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                    reasoning_content="slow_ok",
                    ttft_ms=12.0,
                    elapsed_ms=25.0,
                    usage={"prompt_tokens": 90, "completion_tokens": 18},
                )

            async def aclose(self) -> None:
                return None

        fast_cfg = LLMConfig(dialect="deepseek", base_url="http://127.0.0.1:8000/v1", model="qwen-fast", api_key_value="k_fast")
        slow_cfg = LLMConfig(dialect="deepseek", base_url="https://openrouter.ai/api/v1", model="claude-sonnet-4", api_key_value="k_slow")
        fast_ep = _MockEndpointLLM(fast_cfg, "fast")
        slow_ep = _MockEndpointLLM(slow_cfg, "slow")
        router = DualBrainRouterLLM(fast_ep, slow_llm=slow_ep, slow_enabled=True, slow_reasoning_effort="high")

        chunks = [c async for c in router.stream_fast_action([{"role": "user", "content": "hi"}])]
        assert "".join(chunks).strip() == 'done "fast_ok"'
        assert fast_ep.fast_hits == 1 and slow_ep.fast_hits == 0

        ref_res = await router.reflect_low_thinking([{"role": "user", "content": "verify"}])
        assert ref_res.reasoning_content == "slow_ok"
        assert slow_ep.slow_hits == 1 and fast_ep.slow_hits == 0
        assert slow_ep.seen_efforts == ["high"]

        # Proxy methods: prefill_cache, detect_max_model_len (smaller positive), release_remote_session
        prefill_ms = await router.prefill_cache([{"role": "user", "content": "warm"}])
        assert prefill_ms == 22.0 and getattr(fast_ep, "prefill_hits", 0) == 1 and getattr(slow_ep, "prefill_hits", 0) == 1
        assert await router.detect_max_model_len() == 32768
        await router.release_remote_session()
        assert getattr(fast_ep, "released", 0) == 1 and getattr(slow_ep, "released", 0) == 1

        # Realtime primary dialect automatically collapses Slow Brain back to primary!
        fast_cfg.dialect = "gemini_live"
        await router.reflect_low_thinking([{"role": "user", "content": "verify_rt"}])
        assert fast_ep.slow_hits == 1 and slow_ep.slow_hits == 1

        # Secret wiping zeroes both Fast and Slow keys
        router.clear_secrets()
        assert fast_cfg.api_key_value == "" and fast_cfg.api_key_cleared is True
        assert slow_cfg.api_key_value == "" and slow_cfg.api_key_cleared is True

        # End-to-end DualBrainPlugin config sync: preserve non-DeepSeek dialect & disable thinking on "disabled"
        from skydive_agent.llm.client import UnifiedDualModeLLM

        db_plugin = DualBrainPlugin()
        with tempfile.TemporaryDirectory(prefix="pf_dualbrain_") as db_dir:
            cfg_db = AppConfig()
            cfg_db.llm.dialect = "openai"
            cfg_db.llm.base_url = "https://api.openai.com/v1"
            cfg_db.llm.model = "gpt-4o-mini"
            cfg_db.llm.api_key_value = "k_primary"
            cfg_db.agent.device_target = "windows"
            cfg_db.context.runs_dir = db_dir
            cfg_db.context.persistent_desktop_memory = False
            cfg_db.context.restore_recent_memory = False
            rt_db = SkyDiveRuntime(cfg_db, llm=UnifiedDualModeLLM(cfg_db.llm))
            db_bridge = type(
                "_DbBridge",
                (),
                {
                    "app": None,
                    "session": type("_DbSess", (), {"runtime": rt_db})(),
                },
            )()
            db_plugin.on_bridge_init(db_bridge)
            db_plugin.on_apply_config(
                db_bridge,
                {
                    "slow_llm": {
                        "enabled": True,
                        "url": "https://api.openai.com/v1",
                        "model": "gpt-4.1",
                        "dialect": "openai",
                        "reasoning_effort": "disabled",
                        "token": "k_slow_openai",
                    }
                },
            )
            assert isinstance(rt_db.llm, DualBrainRouterLLM)
            assert rt_db.llm.slow_llm is not None
            assert rt_db.llm.slow_llm.cfg.dialect == "openai", f"Dialect was clobbered: {rt_db.llm.slow_llm.cfg.dialect}"
            assert rt_db.llm.slow_llm.cfg.reflect_reasoning_effort == "none"

            # Verify disabled reasoning on template-kwargs dialect (self-hosted deepseek/vllm) does NOT enable thinking!
            db_plugin.on_apply_config(
                db_bridge,
                {
                    "slow_llm": {
                        "enabled": True,
                        "url": "http://127.0.0.1:8000/v1",
                        "model": "deepseek-v3",
                        "dialect": "deepseek",
                        "reasoning_effort": "disabled",
                        "token": "k_local",
                    }
                },
            )
            assert rt_db.llm.slow_llm is not None
            assert rt_db.llm.slow_llm.cfg.dialect == "deepseek"
            disabled_payload = rt_db.llm.slow_llm.build_low_reflect_payload([{"role": "user", "content": "hi"}])
            tk = disabled_payload.get("chat_template_kwargs") or {}
            assert tk.get("enable_thinking") is False, f"Disabled slow effort leaked enable_thinking=True: {disabled_payload}"
            assert tk.get("thinking_mode") == "chat", disabled_payload
            assert "reasoning_effort" not in disabled_payload, disabled_payload
            await rt_db.aclose()

        # 14a-2. Isolated lightweight JSON helper: unique session_id, effort clamped, orig cfg untouched, Kimi -> low
        class _IsolatingMockLLM:
            def __init__(self, cfg_obj: Any, *, kimi: bool = False) -> None:
                self.cfg = cfg_obj
                self.session_id = "main_sess"
                self.kimi = kimi
                self.calls: list[tuple[str, str, int]] = []

            def _is_kimi_endpoint(self) -> bool:
                return self.kimi

            def for_session(self, sid: str) -> "_IsolatingMockLLM":
                child = _IsolatingMockLLM(self.cfg, kimi=self.kimi)
                child.session_id = sid
                child.calls = self.calls
                return child

            async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                self.calls.append((
                    self.session_id,
                    str(self.cfg.reflect_reasoning_effort),
                    int(self.cfg.reflect_max_tokens),
                ))
                return LLMCallResult(content='{"ok": true}', reasoning_content="", elapsed_ms=1.0, usage={})

        iso_fast = _IsolatingMockLLM(LLMConfig(dialect="deepseek", base_url="http://127.0.0.1:8000/v1", model="fast"))
        iso_slow_cfg = LLMConfig(
            dialect="deepseek",
            base_url="http://127.0.0.1:8000/v1",
            model="slow",
            reflect_reasoning_effort="high",
            reflect_max_tokens=2048,
        )
        iso_slow = _IsolatingMockLLM(iso_slow_cfg)
        iso_router = DualBrainRouterLLM(iso_fast, slow_llm=iso_slow, slow_enabled=True, slow_reasoning_effort="high")
        await invoke_isolated_json_llm(
            iso_router,
            [{"role": "user", "content": "distill"}],
            session_suffix="distill",
            reasoning_effort="disabled",
        )
        assert len(iso_slow.calls) == 1
        sid_d, eff_d, tok_d = iso_slow.calls[0]
        assert sid_d.startswith("pb_distill_") and sid_d != "main_sess", sid_d
        assert eff_d == "none", eff_d
        assert tok_d <= 1024, tok_d
        assert iso_slow_cfg.reflect_reasoning_effort == "high", "Original slow_llm.cfg was mutated!"
        assert iso_slow_cfg.reflect_max_tokens == 2048, "Original slow_llm.cfg max_tokens was mutated!"

        kimi_cfg = LLMConfig(
            dialect="kimi",
            base_url="https://api.kimi.com/coding/v1",
            model="kimi-k2",
            reflect_reasoning_effort="high",
            reflect_max_tokens=2048,
        )
        kimi_ep = _IsolatingMockLLM(kimi_cfg, kimi=True)
        await invoke_isolated_json_llm(
            kimi_ep,
            [{"role": "user", "content": "distill"}],
            session_suffix="consolidate",
            reasoning_effort="disabled",
        )
        assert len(kimi_ep.calls) == 1 and kimi_ep.calls[0][1] == "low", kimi_ep.calls
        assert kimi_cfg.reflect_reasoning_effort == "high"

        # 14b. PlaybookStore: 1500-entry two-level (`scope` + `tags`) isolation, coordinate ban,
        #      space-aware path extraction + auto-only vanished-path pruning, global quota protection,
        #      targeted outcome settlement (no collective punishment), user-safe auto-only consolidation,
        #      zero-intrusion main reflector + async text-only distiller, and smart explicit remember!
        #      zero-intrusion main reflector + async text-only distiller, and smart explicit remember!
        assert contains_pixel_coordinates("点击 (540, 320) 启动按钮")
        assert contains_pixel_coordinates("click 540 320 left")
        assert not contains_pixel_coordinates("在 WeGame 启动英雄联盟需双击桌面图标或按快捷键 Ctrl+Shift+L")

        # Space-aware path extraction: never truncate `C:\Program Files\...` to `C:\Program`!
        assert extract_referenced_paths(r"启动路径为 C:\Program Files\WeChat\WeChat.exe 需从此处运行") == [
            r"C:\Program Files\WeChat\WeChat.exe"
        ]
        assert extract_referenced_paths(r'打开 "D:\My Apps\Tool\run.exe" 检查日志') == [
            r"D:\My Apps\Tool\run.exe"
        ]
        assert extract_referenced_paths(r"默认安装在 C:\Program Files\WeChat 目录") == []

        # Deterministic explicit remember fallback: never blindly bind foreground app!
        assert (
            _fallback_scope_for_remember(
                "B站看视频默认关弹幕",
                DesktopStateSnapshot(window_title="微信", process_name="wechat.exe"),
            )
            == "global"
        )
        assert (
            _fallback_scope_for_remember(
                "这个软件发送消息前先换行",
                DesktopStateSnapshot(window_title="微信", process_name="wechat.exe"),
            )
            == "app:wechat.exe"
        )

        with tempfile.TemporaryDirectory(prefix="pf_playbook_") as pb_dir:
            pb_file = Path(pb_dir) / "agent_playbook.json"
            store = PlaybookStore(pb_file)

            # Coordinate-polluted rule MUST be rejected!
            assert store.add_or_update(rule="直接 click 640 480 点开始", scope="app:wegame.exe") is None

            # Multi-website coexistence under the SAME `msedge.exe` process!
            e_bili = store.add_or_update(
                rule="B站播放器调倍速需先移动鼠标呼出底栏控制条",
                scope="app:msedge.exe",
                tags=["bilibili", "哔哩哔哩", "播放器", "倍速"],
                source="auto",
            )
            e_gh = store.add_or_update(
                rule="GitHub 合并 PR 前先检查底部 Checks 状态折叠区",
                scope="app:msedge.exe",
                tags=["github", "pull", "request", "合并"],
                source="auto",
            )
            assert e_bili is not None and e_gh is not None

            # Vanished local path entry: `auto` pruned in <1ms; `user` pinned rule MUST NEVER be auto-deleted!
            vanished_exe = str(Path(pb_dir) / "uninstalled_dir" / "old_launcher.exe")
            e_stale_path = store.add_or_update(
                rule=f"旧启动器位于 {vanished_exe} 需从此处拉起",
                scope="global",
                tags=["启动器"],
                source="auto",
            )
            e_user_missing_path = store.add_or_update(
                rule=f"用户保留路径 {vanished_exe} 勿自动删除",
                scope="global",
                tags=["启动器"],
                source="user",
            )
            assert e_stale_path is not None and e_user_missing_path is not None

            # User-pinned rule -> NEVER expires even if 200 days old; cold `auto` rule >90d DOES expire!
            old_ts = time.time() - (150.0 * 86400.0)
            e_user_old = store.add_or_update(
                rule="所有代码片段输入一律优先使用 paste 粘贴避免输入法吞字符",
                scope="global",
                tags=["代码", "粘贴"],
                source="user",
                now=old_ts,
            )
            e_auto_old = store.add_or_update(
                rule="过期冷门自动规则测试项",
                scope="app:oldcold.exe",
                tags=["冷门"],
                source="auto",
                now=old_ts,
            )
            assert e_user_old is not None and e_auto_old is not None
            store.prune_expired_and_cap(now=time.time())
            alive_ids = {e.id for e in store.entries}
            assert e_user_old.id in alive_ids, "User-pinned rule must NEVER auto-expire!"
            assert e_auto_old.id not in alive_ids, "Cold >90d auto rule should be pruned!"

            # Sub-scenario precision: browsing Bilibili in `msedge.exe` wakes Bilibili + user global,
            # while GitHub rule stays at 0 tokens AND vanished-path rule is deleted!
            bili_snap = DesktopStateSnapshot(
                window_title="哔哩哔哩 (゜-゜)つロ 干杯~-bilibili - Microsoft Edge",
                process_name="msedge.exe",
            )
            hits_bili = store.retrieve_relevant(goal_text="把当前B站视频调成2倍速并粘贴代码评论", snap=bili_snap)
            hit_bili_ids = {e.id for e in hits_bili}
            assert e_bili.id in hit_bili_ids
            assert e_gh.id not in hit_bili_ids, "Unrelated website rule in same browser leaked into prompt!"
            assert e_stale_path.id not in {e.id for e in store.entries}, "Vanished local path entry was not pruned!"
            assert e_user_missing_path.id in {e.id for e in store.entries}, "User entry with missing path was auto-deleted!"
            store.remove_by_id(e_user_missing_path.id)

            # Switching browser tab to GitHub wakes ONLY GitHub rule when Bilibili was already injected (Delta)!
            gh_snap = DesktopStateSnapshot(
                window_title="Pull Request #42 · playfast/github - Microsoft Edge",
                process_name="msedge.exe",
            )
            hits_gh = store.retrieve_relevant(
                goal_text="检查并合并这个 GitHub PR",
                snap=gh_snap,
                exclude_ids=hit_bili_ids,
            )
            assert [e.id for e in hits_gh] == [e_gh.id]

            # Minimized background window `[minimized]` MUST still match `app:<proc>` Playbook rules!
            e_min_app = store.add_or_update(
                rule="最小化测试软件恢复后点左侧连接按钮",
                scope="app:minapp.exe",
                tags=["连接"],
                source="auto",
            )
            assert e_min_app is not None
            min_snap = DesktopStateSnapshot(
                window_title="Desktop",
                process_name="explorer.exe",
                open_windows=('"MinApp 主界面" (minapp.exe) [minimized]',),
            )
            hits_min = store.retrieve_relevant(goal_text="点击连接按钮", snap=min_snap)
            assert e_min_app.id in {e.id for e in hits_min}, (
                f"Minimized background window failed to match app:minapp.exe rule: {hits_min}"
            )
            store.remove_by_id(e_min_app.id)

            # Global quota protection: 4 global user rules + 2 active app rules -> both app rules MUST be returned!
            quota_ids: list[str] = []
            for qi in range(4):
                qe = store.add_or_update(
                    rule=f"全局配额规则编号{qi}：操作 quotaapp 时保持谨慎",
                    scope="global",
                    tags=["quotaapp", "操作"],
                    source="user",
                )
                assert qe is not None
                quota_ids.append(qe.id)
            qa1 = store.add_or_update(
                rule="QuotaApp 左侧面板需先展开列表再点运行",
                scope="app:quotaapp.exe",
                tags=["quotaapp", "展开"],
                source="auto",
            )
            qa2 = store.add_or_update(
                rule="QuotaApp 弹窗确认时使用回车快捷键",
                scope="app:quotaapp.exe",
                tags=["quotaapp", "确认"],
                source="auto",
            )
            assert qa1 is not None and qa2 is not None
            quota_hits = store.retrieve_relevant(
                goal_text="操作 quotaapp 展开列表并确认",
                snap=DesktopStateSnapshot(window_title="QuotaApp", process_name="quotaapp.exe"),
                top_k=4,
            )
            quota_hit_ids = {e.id for e in quota_hits}
            assert qa1.id in quota_hit_ids and qa2.id in quota_hit_ids, f"Global rules crowded out app rules: {quota_hits}"
            assert sum(1 for e in quota_hits if e.scope == "global") <= 2
            for qid in quota_ids + [qa1.id, qa2.id]:
                store.remove_by_id(qid)

            # Targeted empirical falsification (NO collective punishment!):
            # 1) Succeeding task even with `had_stumble=True` resets `fail_streak=0` and NEVER evicts!
            assert store.settle_task_outcome({e_gh.id}, succeeded_cleanly=False, had_stumble=True, active_scopes={"app:msedge.exe"}) == []
            assert e_gh.fail_streak == 1
            assert store.settle_task_outcome({e_gh.id}, succeeded_cleanly=True, had_stumble=True, active_scopes={"app:msedge.exe"}) == []
            assert e_gh.fail_streak == 0 and e_gh.hit_count >= 1
            # 2) Failing task only penalizes `auto` entries inside `active_scopes` (innocent global & user stay untouched!)
            g_innocent = store.add_or_update(rule="无辜全局自动规则测试项", scope="global", tags=["全局"], source="auto")
            u_immune = store.add_or_update(rule="免疫用户钉死规则测试项", scope="app:msedge.exe", tags=["github"], source="user")
            assert g_innocent is not None and u_immune is not None
            assert store.settle_task_outcome(
                {e_gh.id, g_innocent.id, u_immune.id},
                succeeded_cleanly=False,
                active_scopes={"app:msedge.exe"},
            ) == []
            evicted = store.settle_task_outcome(
                {e_gh.id, g_innocent.id, u_immune.id},
                succeeded_cleanly=False,
                active_scopes={"app:msedge.exe"},
            )
            assert evicted == [e_gh.id], f"Unexpected eviction set: {evicted}"
            assert all(e.id != e_gh.id for e in store.entries)
            assert any(e.id == g_innocent.id and e.fail_streak == 0 for e in store.entries)
            assert any(e.id == u_immune.id and e.fail_streak == 0 for e in store.entries)
            # 3) Explicit `invalidate_ids` deletes targeted `auto` entry immediately, refuses to delete `user`!
            inv_evicted = store.settle_task_outcome(
                {g_innocent.id, u_immune.id},
                succeeded_cleanly=True,
                invalidate_ids={g_innocent.id, u_immune.id},
            )
            assert inv_evicted == [g_innocent.id]
            assert any(e.id == u_immune.id for e in store.entries)
            store.remove_by_id(u_immune.id)

            # Idle same-topic consolidation: 3 overlapping fragments on WeGame LOL region merge into 1 crisp rule,
            # WITHOUT touching unrelated WeGame gift-notification rule!
            e_wg_other = store.add_or_update(
                rule="WeGame 领礼包需点击右上角铃铛通知栏",
                scope="app:wegame.exe",
                tags=["礼包", "铃铛", "通知"],
                source="auto",
            )
            f1 = store.add_or_update(
                rule="WeGame 启动英雄联盟前要先点左下角切换大区面板",
                scope="app:wegame.exe",
                tags=["英雄联盟", "启动", "选大区"],
                source="auto",
            )
            f2 = store.add_or_update(
                rule="在 WeGame 里开英雄联盟必须先确认左下角选大区再点启动",
                scope="app:wegame.exe",
                tags=["英雄联盟", "选大区", "启动"],
                source="auto",
            )
            f3 = store.add_or_update(
                rule="WeGame 英雄联盟选大区列表需双击目标服务器名称确认",
                scope="app:wegame.exe",
                tags=["英雄联盟", "选大区", "双击"],
                source="auto",
            )
            assert e_wg_other and f1 and f2 and f3

            class _ConsolidationStubLLM:
                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    return LLMCallResult(
                        content='{"rules": [{"tags": ["英雄联盟", "选大区", "启动"], "rule": "启动英雄联盟前先在左下角双击选定大区"}]}',
                        reasoning_content="",
                        ttft_ms=3.0,
                        elapsed_ms=6.0,
                        usage={},
                    )

            merged_cnt = await consolidate_topic_cluster_async(store, f3, _ConsolidationStubLLM())
            assert merged_cnt == 1
            wg_rules = [e for e in store.entries if e.scope == "app:wegame.exe"]
            assert any(e.id == e_wg_other.id for e in wg_rules), "Unrelated sub-topic rule in WeGame was touched!"
            assert len(wg_rules) == 2, f"Expected 1 untouched + 1 consolidated rule (=2), got {wg_rules}"

            # User-safe auto-only consolidation: `user` entry is NEVER included in cluster or mutated/downgraded!
            u_pin = store.add_or_update(
                rule="用户钉死规则：WeGame 英雄联盟始终选电一艾欧尼亚",
                scope="app:wegame.exe",
                tags=["英雄联盟", "选大区", "艾欧尼亚"],
                source="user",
            )
            a1 = store.add_or_update(rule="自动碎片一：WeGame 选大区列表先下拉", scope="app:wegame.exe", tags=["英雄联盟", "选大区", "列表"], source="auto")
            a2 = store.add_or_update(rule="自动碎片二：WeGame 选大区列表支持搜索", scope="app:wegame.exe", tags=["英雄联盟", "选大区", "搜索"], source="auto")
            a3 = store.add_or_update(rule="自动碎片三：WeGame 选大区确认要双击大区", scope="app:wegame.exe", tags=["英雄联盟", "选大区", "双击"], source="auto")
            assert u_pin and a1 and a2 and a3
            auto_cluster = store.find_overlapping_topic_cluster(a3, min_cluster=3, auto_only=True)
            assert all(e.source != "user" for e in auto_cluster) and len(auto_cluster) >= 3
            assert store.replace_cluster_with_consolidated([u_pin, a1, a2], [{"tags": ["t"], "rule": "不允许覆盖用户"}]) == 0

            class _CoveredByUserStubLLM:
                def __init__(self) -> None:
                    self.prompts: list[str] = []

                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    self.prompts.append(str(messages[-1].get("content")))
                    return LLMCallResult(content='{"rules": []}', reasoning_content="", elapsed_ms=1.0, usage={})

            cov_llm = _CoveredByUserStubLLM()
            removed_cov = await consolidate_topic_cluster_async(store, a3, cov_llm)
            assert removed_cov == len(auto_cluster) and any("user read-only" in p for p in cov_llm.prompts)
            assert any(e.id == u_pin.id and e.source == "user" for e in store.entries), "User rule was altered/dropped!"

            # Optimistic CAS guard: if user clears or undoes an entry while consolidation LLM is in-flight,
            # consolidation MUST abort cleanly without resurrecting cleared/undone entries!
            c1 = store.add_or_update(rule="测试并发合并碎片一：点左侧导航", scope="app:race.exe", tags=["并发", "导航"])
            c2 = store.add_or_update(rule="测试并发合并碎片二：先开左侧导航栏", scope="app:race.exe", tags=["并发", "导航"])
            c3 = store.add_or_update(rule="测试并发合并碎片三：左侧导航需单击展开", scope="app:race.exe", tags=["并发", "导航"])
            assert c1 and c2 and c3

            class _RaceClearDuringConsolidationLLM:
                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    # Simulate user clicking "撤销" on `c2` while background LLM call is awaiting response!
                    assert store.remove_by_id(c2.id)
                    return LLMCallResult(
                        content='{"rules": [{"tags": ["并发", "导航"], "rule": "单击展开左侧导航栏"}]}',
                        reasoning_content="",
                        ttft_ms=1.0,
                        elapsed_ms=2.0,
                        usage={},
                    )

            aborted_cnt = await consolidate_topic_cluster_async(store, c3, _RaceClearDuringConsolidationLLM())
            assert aborted_cnt == 0, "Consolidation must abort when cluster was concurrently undone/cleared!"
            assert all(e.id != c2.id for e in store.entries), "Undone entry must stay deleted!"

            # End-to-end runtime closed loop:
            # 1) Explicit user voice/text "记住：..." classifies scope/transient without blind fg binding;
            # 2) Zero-intrusion main reflector (NEVER contains `playbook_lesson`);
            # 3) Post-task async distiller extracts rules on friction / multi-round replan / bash recovery;
            # 4) Smooth 1-round task (even with 1 transient no-effect click) runs 0 distiller calls!
            ws_emitted: list[dict[str, Any]] = []
            cur_os_snap = {"snap": DesktopStateSnapshot(window_title="WeGame 主页", process_name="wegame.exe")}

            class _PbWriter:
                def send_json(self, kind: int, obj: dict[str, Any]) -> None:
                    ws_emitted.append(obj)

            class _PbOsStub(hb.HostOSBackend):
                device_target = "windows"

                def list_displays(self) -> list[dict[str, Any]]:
                    return [{"id": 1, "left": 0, "top": 0, "width": 320, "height": 180, "primary": True}]

                def resolve_display(self, display_target: str) -> dict[str, Any]:
                    return self.list_displays()[0]

                def capture_screen(self, *, max_edge: int, display_target: str) -> Any:
                    return None

                def crop_roi_image(self, raw_image: Any, roi_bounds: tuple[int, int, int, int], *, max_edge: int) -> Any:
                    return raw_image, (0, 0, 320, 180)

                def create_executor(self, **kwargs: Any) -> Any:
                    return None

                def launch_detached(self, target: str) -> bool:
                    return True

                def get_playfast_data_dir(self) -> Path:
                    return Path(pb_dir)

                def query_desktop_state(self) -> DesktopStateSnapshot:
                    return cur_os_snap["snap"]

            pb_bridge = type(
                "_PbBridge",
                (),
                {
                    "os_backend": _PbOsStub(),
                    "writer": _PbWriter(),
                    "playbook_enabled": True,
                    "playbook_path": str(Path(pb_dir) / "runtime_playbook.json"),
                    "_playbook_store": None,
                    "_playbook_bg_tasks": set(),
                    "_playbook_consolidate_task": None,
                    "_playbook_active_goals": 0,
                    "_playbook_goal_seq": 0,
                    "playbook_consolidate_debounce_s": 0.05,
                    "no_effect_max_streak": 3,
                    "adaptive_settle_enabled": False,
                    "desktop_perception_enabled": True,
                    "goal_text": "",
                    "goal_state": "",
                    "executor": object(),
                    "session": None,
                },
            )()
            prev_mgr_b = hb.DEFAULT_PLUGIN_MANAGER.active_bridge
            hb.DEFAULT_PLUGIN_MANAGER.active_bridge = pb_bridge
            try:
                cfg_pb = AppConfig()
                cfg_pb.agent.dry_run = False
                cfg_pb.agent.auto_capture_screen = False
                cfg_pb.agent.fast_burst_max_steps = 1
                cfg_pb.agent.post_action_settle_ms = 0
                cfg_pb.agent.coord_space = "pixel"
                cfg_pb.context.runs_dir = str(Path(pb_dir) / "runs")
                cfg_pb.context.persistent_desktop_memory = False
                cfg_pb.context.restore_recent_memory = False

                fr_pb = ScreenFrame(
                    jpeg_bytes=b"\xff\xd8\xff\xe0" + b"\x00" * 80,
                    width=320,
                    height=180,
                    seq=1,
                    ts=time.time(),
                    display_bounds=(0, 0, 320, 180),
                    display_id="1",
                )

                class _StumbleThenRecoverExecutor:
                    def __init__(self) -> None:
                        self.calls = 0

                    async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> ActionResult:
                        self.calls += 1
                        if self.calls == 1:
                            return ActionResult(command=cmd, ok=False, error="single_click_ignored", elapsed_ms=1.0)
                        return ActionResult(command=cmd, ok=True, elapsed_ms=1.0)

                rt_pb = SkyDiveRuntime(
                    cfg_pb,
                    executor=_StumbleThenRecoverExecutor(),
                    frame_provider=lambda s: ScreenFrame(
                        jpeg_bytes=fr_pb.jpeg_bytes,
                        width=320,
                        height=180,
                        seq=s,
                        ts=time.time() + 0.001,
                        display_bounds=(0, 0, 320, 180),
                        display_id="1",
                    ),
                    fresh_frame_provider=lambda s: ScreenFrame(
                        jpeg_bytes=fr_pb.jpeg_bytes,
                        width=320,
                        height=180,
                        seq=s,
                        ts=time.time() + 0.001,
                        display_bounds=(0, 0, 320, 180),
                        display_id="1",
                    ),
                )
                rt_pb._store_captured_frame(fr_pb, "init_pb")

                class _RecoverAndLearnLLM:
                    def __init__(self) -> None:
                        self.step = 0
                        self.reflect_step = 0
                        self.reflect_prompts: list[str] = []
                        self.distill_prompts: list[str] = []
                        self.remember_prompts: list[str] = []
                        self.last_usage = {"prompt_tokens": 50, "completion_tokens": 8}
                        self.last_ttft_ms = 3.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.step += 1
                        if self.step == 1:
                            yield "click 100 80\n"
                        else:
                            yield "double_click 100 80\n"

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        prompt_txt = str(messages[-1].get("content"))
                        if "User utterance to remember:" in prompt_txt:
                            self.remember_prompts.append(prompt_txt)
                            if "B站" in prompt_txt or "弹幕" in prompt_txt:
                                return LLMCallResult(
                                    content=(
                                        '{"is_persistent_habit": true, "scope": "global", '
                                        '"tags": ["bilibili", "B站", "弹幕"], '
                                        '"rule": "B站看视频默认关闭弹幕", "replace_id": ""}'
                                    ),
                                    reasoning_content="",
                                    elapsed_ms=2.0,
                                    usage={},
                                )
                            return LLMCallResult(
                                content=(
                                    '{"is_persistent_habit": true, "scope": "global", '
                                    '"tags": ["长文本", "paste", "粘贴"], '
                                    '"rule": "输入长文本统一使用 paste", "replace_id": ""}'
                                ),
                                reasoning_content="",
                                elapsed_ms=2.0,
                                usage={},
                            )
                        if "Extract ONLY genuinely reusable cross-session desktop procedures" in prompt_txt:
                            self.distill_prompts.append(prompt_txt)
                            return LLMCallResult(
                                content=(
                                    '{"upsert": [{"scope": "app:wegame.exe", "tags": ["桌面图标", "启动"], '
                                    '"rule": "WeGame 游戏条目需使用 double_click 双击才能启动", "replace_id": ""}], '
                                    '"invalidate_ids": []}'
                                ),
                                reasoning_content="",
                                elapsed_ms=3.0,
                                usage={},
                            )
                        self.reflect_step += 1
                        self.reflect_prompts.append(prompt_txt)
                        if self.reflect_step == 1:
                            return LLMCallResult(
                                content='{"task_completed": false, "should_continue": true, "next_action_plan": "Use double_click 100 80"}',
                                reasoning_content="",
                                ttft_ms=3.0,
                                elapsed_ms=5.0,
                                usage={},
                            )
                        return LLMCallResult(
                            content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                            reasoning_content="",
                            ttft_ms=3.0,
                            elapsed_ms=5.0,
                            usage={},
                        )

                    async def aclose(self) -> None:
                        return None

                pb_llm = _RecoverAndLearnLLM()
                rt_pb.llm = pb_llm
                rt_pb.reflector.llm = pb_llm

                rt_pb_events: list[Any] = []
                rt_pb.on_event(lambda ev: rt_pb_events.append(ev))

                # Explicit user voice/text remember & forget:
                # must return to idle, emit visible assistant.reply + task.completed, and NOT save on early_partial!
                pb_plugin = hb.DEFAULT_PLUGIN_MANAGER.get("playbook")
                assert pb_plugin is not None
                rt_store = pb_plugin._get_store(pb_bridge)

                # Early partial speech must NOT prematurely persist a remember directive!
                partial_out = await rt_pb._run_goal(
                    "记住：半句语音不应该被保存",
                    source="voice_partial",
                    early_partial=True,
                )
                assert partial_out.get("playbook_action") is None
                assert all("半句语音不应该被保存" not in e.rule for e in rt_store.entries)
                pb_llm.step = 0
                pb_llm.reflect_step = 0
                rt_pb_events.clear()

                rem_out = await rt_pb.submit_text("记住：以后输入长文本统一使用 paste", wait=True)
                assert rem_out.get("playbook_action") == "remember"
                assert pb_llm.step == 0, "Explicit user `记住：...` should not waste VLM screenshot calls!"
                assert rt_pb.is_idle is True and rt_pb._state == "idle" and rt_pb._current_goal is None
                assert any(
                    ev.type == "assistant.reply" and ev.data.get("source") == "verification" and "已记住" in str(ev.data.get("text"))
                    for ev in rt_pb_events
                ), f"Missing visible assistant.reply on remember: {rt_pb_events}"
                assert any(
                    ev.type == "task.completed" and ev.data.get("status") == "completed"
                    for ev in rt_pb_events
                ), f"Missing task.completed on remember: {rt_pb_events}"

                # Explicit forget also restores idle and emits reply + task.completed
                rt_pb_events.clear()
                fg_out = await rt_pb.submit_text("忘掉关于长文本的经验", wait=True)
                assert fg_out.get("playbook_action") == "forget" and fg_out.get("removed", 0) >= 1
                assert rt_pb.is_idle is True and rt_pb._state == "idle" and rt_pb._current_goal is None
                assert any(
                    ev.type == "assistant.reply" and ev.data.get("source") == "verification"
                    for ev in rt_pb_events
                )
                assert any(
                    ev.type == "task.completed" and ev.data.get("status") == "completed"
                    for ev in rt_pb_events
                )

                # Explicit remember while focused on WeChat MUST NOT blindly bind `app:wechat.exe`!
                cur_os_snap["snap"] = DesktopStateSnapshot(window_title="微信", process_name="wechat.exe")
                pb_llm.step = 0
                rem_bili = await rt_pb.submit_text("记住：B站看视频默认关弹幕", wait=True)
                assert rem_bili.get("playbook_action") == "remember"
                assert any(e.scope == "global" and "弹幕" in e.rule for e in rt_store.entries), (
                    f"Foreground wechat.exe leaked into unrelated remember rule: {rt_store.entries}"
                )
                assert all(e.scope != "app:wechat.exe" for e in rt_store.entries)
                cur_os_snap["snap"] = DesktopStateSnapshot(window_title="WeGame 主页", process_name="wegame.exe")

                # Transient utterance MUST NOT be swallowed as a persistent habit!
                pb_llm.step = 0
                pb_llm.reflect_step = 0
                pb_llm.distill_prompts.clear()
                trans_out = await rt_pb.submit_text("记住这个报错信息，一会发给张三", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert trans_out.get("playbook_action") is None, f"Transient remember short-circuited: {trans_out}"
                assert pb_llm.step >= 1
                assert all("报错信息" not in e.rule for e in rt_store.entries)
                rt_store.clear()

                # Stumble on step 1 -> recover on step 2 -> main reflector has ZERO `playbook_lesson` prompt,
                # post-task async distiller extracts lesson & emits `playbook.learned` toast!
                rt_pb.executor.calls = 0
                pb_llm.step = 0
                pb_llm.reflect_step = 0
                pb_llm.reflect_prompts.clear()
                pb_llm.distill_prompts.clear()
                ws_emitted.clear()
                rec_out = await rt_pb.submit_text("启动 WeGame 里的游戏", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert rec_out["status"] == "completed"
                assert all("playbook_lesson" not in p for p in pb_llm.reflect_prompts), (
                    f"Main reflector prompt was polluted: {pb_llm.reflect_prompts}"
                )
                assert len(pb_llm.distill_prompts) == 1, f"Expected 1 distiller call, got {len(pb_llm.distill_prompts)}"
                learned_ev = [e for e in ws_emitted if e.get("type") == "playbook.learned"]
                assert len(learned_ev) == 1 and learned_ev[0]["data"]["source"] == "auto"
                learned_id = learned_ev[0]["data"]["id"]

                # 1-click Undo via `playbook.undo` removes the auto-learned entry immediately!
                handled_undo = await pb_plugin.on_client_ws_message(
                    pb_bridge, "playbook.undo", {"id": learned_id}, ""
                )
                assert handled_undo is True
                assert all(e.id != learned_id for e in rt_store.entries)

                # Compound remember + immediate action command must NOT short-circuit!
                pb_llm.step = 0
                pb_llm.reflect_step = 0
                pb_llm.reflect_prompts.clear()
                pb_llm.distill_prompts.clear()
                ws_emitted.clear()
                comp_out = await rt_pb.submit_text("记住以后先点左下角选大区，现在帮我启动游戏", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert comp_out.get("playbook_action") is None, f"Compound command short-circuited: {comp_out}"
                assert pb_llm.step >= 1, "Compound remember+action should run normal VLM task flow!"
                assert all("playbook_lesson" not in p for p in pb_llm.reflect_prompts)
                assert len(pb_llm.distill_prompts) == 1
                assert any(e.get("type") == "playbook.learned" and e["data"]["source"] == "user" for e in ws_emitted)
                rt_store.clear()

                # Smooth 1-round task (even with 1 transient no-effect click that self-heals next step) -> 0 distiller calls!
                cfg_sm = AppConfig()
                cfg_sm.agent.dry_run = False
                cfg_sm.agent.auto_capture_screen = False
                cfg_sm.agent.fast_burst_max_steps = 5
                cfg_sm.agent.post_action_settle_ms = 0
                cfg_sm.agent.coord_space = "pixel"
                cfg_sm.context.runs_dir = str(Path(pb_dir) / "runs_sm")
                cfg_sm.context.persistent_desktop_memory = False
                cfg_sm.context.restore_recent_memory = False
                fr_sm_1 = _make_jpeg_frame((30, 30, 40), 1)
                fr_sm_2 = _make_jpeg_frame((180, 190, 200), 2)
                sm_cap = {"n": 0}

                def _sm_frame(s: int) -> ScreenFrame:
                    sm_cap["n"] += 1
                    base = fr_sm_1 if sm_cap["n"] <= 2 else fr_sm_2
                    return ScreenFrame(
                        jpeg_bytes=base.jpeg_bytes,
                        width=320,
                        height=180,
                        seq=s,
                        ts=time.time() + 0.001,
                        display_bounds=(0, 0, 320, 180),
                        display_id="1",
                    )

                class _SmoothLLM:
                    def __init__(self) -> None:
                        self.fast_n = 0
                        self.distill_n = 0
                        self.last_usage = {"prompt_tokens": 50, "completion_tokens": 8}
                        self.last_ttft_ms = 2.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.fast_n += 1
                        if self.fast_n == 1:
                            yield "click 100 80\n"  # 1st click: 0% diff transient miss
                        elif self.fast_n == 2:
                            yield "click 120 80\n"  # 2nd click: changes screen
                        else:
                            yield 'done "smooth ok"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        txt = str(messages[-1].get("content"))
                        if "Extract ONLY genuinely reusable cross-session desktop procedures" in txt:
                            self.distill_n += 1
                            return LLMCallResult(content='{"upsert": [], "invalidate_ids": []}', reasoning_content="", elapsed_ms=1.0, usage={})
                        assert "playbook_lesson" not in txt
                        return LLMCallResult(
                            content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                            reasoning_content="",
                            elapsed_ms=2.0,
                            usage={},
                        )

                    async def aclose(self) -> None:
                        return None

                class _SimpleOkExecutor:
                    async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> ActionResult:
                        return ActionResult(command=cmd, ok=True, elapsed_ms=1.0)

                rt_sm = SkyDiveRuntime(
                    cfg_sm,
                    executor=_SimpleOkExecutor(),
                    frame_provider=_sm_frame,
                    fresh_frame_provider=_sm_frame,
                )
                rt_sm._store_captured_frame(fr_sm_1, "init_sm")
                llm_sm = _SmoothLLM()
                rt_sm.llm = llm_sm
                rt_sm.reflector.llm = llm_sm
                out_sm = await rt_sm.submit_text("普通顺畅点一下完成", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert out_sm["status"] == "completed" and llm_sm.distill_n == 0, (
                    f"Smooth task with 1 transient miss triggered distiller: distill_n={llm_sm.distill_n}"
                )
                await rt_sm.aclose()

                # Multi-round replanning (M1): 2-round smooth task triggers 0 distillation calls;
                # 3-round replanning (>=3 rounds, >=2 replans) MUST trigger distiller!
                mr_cap = {"n": 0}

                def _mr_frame(s: int) -> ScreenFrame:
                    mr_cap["n"] += 1
                    col = (40 + mr_cap["n"] * 40, 80, 120)
                    f = _make_jpeg_frame(col, s)
                    return ScreenFrame(
                        jpeg_bytes=f.jpeg_bytes,
                        width=320,
                        height=180,
                        seq=s,
                        ts=time.time() + 0.001,
                        display_bounds=(0, 0, 320, 180),
                        display_id="1",
                    )

                class _MultiRoundReplanLLM:
                    def __init__(self, rounds_before_done: int) -> None:
                        self.rounds_before_done = rounds_before_done
                        self.fast_n = 0
                        self.ref_n = 0
                        self.distill_prompts: list[str] = []
                        self.last_usage = {"prompt_tokens": 50, "completion_tokens": 8}
                        self.last_ttft_ms = 2.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.fast_n += 1
                        yield f"click {90 + self.fast_n * 20} 90\n"

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        txt = str(messages[-1].get("content"))
                        if "Extract ONLY genuinely reusable cross-session desktop procedures" in txt:
                            self.distill_prompts.append(txt)
                            return LLMCallResult(
                                content=(
                                    '{"upsert": [{"scope": "app:wegame.exe", "tags": ["菜单", "入口"], '
                                    '"rule": "跳过左侧旧入口直接点右侧设置按钮", "replace_id": ""}], '
                                    '"invalidate_ids": []}'
                                ),
                                reasoning_content="",
                                elapsed_ms=1.0,
                                usage={},
                            )
                        self.ref_n += 1
                        if self.ref_n < self.rounds_before_done:
                            return LLMCallResult(
                                content=f'{{"task_completed": false, "should_continue": true, "next_action_plan": "Wrong menu step {self.ref_n}"}}',
                                reasoning_content="",
                                elapsed_ms=2.0,
                                usage={},
                            )
                        return LLMCallResult(
                            content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                            reasoning_content="",
                            elapsed_ms=2.0,
                            usage={},
                        )

                    async def aclose(self) -> None:
                        return None

                cfg_mr = AppConfig()
                cfg_mr.agent.dry_run = False
                cfg_mr.agent.auto_capture_screen = False
                cfg_mr.agent.fast_burst_max_steps = 1
                cfg_mr.agent.post_action_settle_ms = 0
                cfg_mr.agent.coord_space = "pixel"
                cfg_mr.context.runs_dir = str(Path(pb_dir) / "runs_mr")
                cfg_mr.context.persistent_desktop_memory = False
                cfg_mr.context.restore_recent_memory = False

                rt_mr2 = SkyDiveRuntime(
                    cfg_mr,
                    executor=_SimpleOkExecutor(),
                    frame_provider=_mr_frame,
                    fresh_frame_provider=_mr_frame,
                )
                rt_mr2._store_captured_frame(_mr_frame(1), "init_mr2")
                llm_mr2 = _MultiRoundReplanLLM(rounds_before_done=2)
                rt_mr2.llm = llm_mr2
                rt_mr2.reflector.llm = llm_mr2
                out_mr2 = await rt_mr2.submit_text("正常两段式任务", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert out_mr2["status"] == "completed" and len(llm_mr2.distill_prompts) == 0, (
                    f"2-round smooth task should NOT trigger distillation: {llm_mr2.distill_prompts}"
                )
                await rt_mr2.aclose()

                rt_mr = SkyDiveRuntime(
                    cfg_mr,
                    executor=_SimpleOkExecutor(),
                    frame_provider=_mr_frame,
                    fresh_frame_provider=_mr_frame,
                )
                rt_mr._store_captured_frame(_mr_frame(1), "init_mr")
                llm_mr = _MultiRoundReplanLLM(rounds_before_done=3)
                rt_mr.llm = llm_mr
                rt_mr.reflector.llm = llm_mr
                out_mr = await rt_mr.submit_text("走弯路三轮纠偏打开设置", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert out_mr["status"] == "completed" and len(llm_mr.distill_prompts) == 1
                assert any("跳过左侧旧入口" in e.rule for e in rt_store.entries)
                await rt_mr.aclose()
                rt_store.clear()

                # `evaluate_with_bash` direct completion -> MUST trigger distiller with bash summary!
                class _BashFinishLLM:
                    def __init__(self) -> None:
                        self.ref_n = 0
                        self.distill_prompts: list[str] = []
                        self.last_usage = {"prompt_tokens": 50, "completion_tokens": 8}
                        self.last_ttft_ms = 2.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        yield 'escalate "check via bash"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        txt = str(messages[-1].get("content"))
                        if "Extract ONLY genuinely reusable cross-session desktop procedures" in txt:
                            self.distill_prompts.append(txt)
                            return LLMCallResult(
                                content=(
                                    '{"upsert": [{"scope": "global", "tags": ["bash", "版本"], '
                                    '"rule": "查询环境配置优先使用 run_bash", "replace_id": ""}], '
                                    '"invalidate_ids": []}'
                                ),
                                reasoning_content="",
                                elapsed_ms=1.0,
                                usage={},
                            )
                        self.ref_n += 1
                        if self.ref_n == 1:
                            return LLMCallResult(
                                content='{"task_completed": false, "should_continue": true, "next_action_plan": "run_bash echo BASH_OK_TOKEN"}',
                                reasoning_content="",
                                elapsed_ms=2.0,
                                usage={},
                            )
                        return LLMCallResult(
                            content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                            reasoning_content="",
                            elapsed_ms=2.0,
                            usage={},
                        )

                    async def aclose(self) -> None:
                        return None

                cfg_bs = AppConfig()
                cfg_bs.agent.dry_run = False
                cfg_bs.agent.auto_capture_screen = False
                cfg_bs.agent.allow_slow_bash = True
                cfg_bs.agent.fast_burst_max_steps = 1
                cfg_bs.agent.post_action_settle_ms = 0
                cfg_bs.agent.coord_space = "pixel"
                cfg_bs.context.runs_dir = str(Path(pb_dir) / "runs_bs")
                cfg_bs.context.persistent_desktop_memory = False
                cfg_bs.context.restore_recent_memory = False
                rt_bs = SkyDiveRuntime(
                    cfg_bs,
                    executor=_SimpleOkExecutor(),
                    frame_provider=_mr_frame,
                    fresh_frame_provider=_mr_frame,
                )
                rt_bs._store_captured_frame(_mr_frame(1), "init_bs")
                llm_bs = _BashFinishLLM()
                rt_bs.llm = llm_bs
                rt_bs.reflector.llm = llm_bs
                out_bs = await rt_bs.submit_text("用命令行查一下状态", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert out_bs["status"] == "completed" and len(llm_bs.distill_prompts) == 1
                assert "BASH_OK_TOKEN" in llm_bs.distill_prompts[0], llm_bs.distill_prompts[0]
                assert any("run_bash" in e.rule for e in rt_store.entries)
                await rt_bs.aclose()
                rt_store.clear()

                # Debounced idle consolidation cancels cleanly when a new goal starts!
                d1 = rt_store.add_or_update(rule="防抖测试碎片一：点设置打开高级", scope="app:wegame.exe", tags=["防抖", "高级"], source="auto")
                d2 = rt_store.add_or_update(rule="防抖测试碎片二：高级设置在左下", scope="app:wegame.exe", tags=["防抖", "高级"], source="auto")
                d3 = rt_store.add_or_update(rule="防抖测试碎片三：打开高级设置需等待", scope="app:wegame.exe", tags=["防抖", "高级"], source="auto")
                assert d1 and d2 and d3
                deb_hits = {"n": 0}

                class _DebounceLLM:
                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        deb_hits["n"] += 1
                        return LLMCallResult(content='{"rules": [{"tags": ["防抖", "高级"], "rule": "合并后防抖规则"}]}', reasoning_content="", elapsed_ms=1.0, usage={})

                pb_bridge.playbook_consolidate_debounce_s = 0.08
                pb_plugin._schedule_idle_consolidation(pb_bridge, rt_store, d3, _DebounceLLM())
                deb_task = pb_bridge._playbook_consolidate_task
                assert deb_task is not None
                pb_plugin._cancel_pending_consolidation(pb_bridge)
                await asyncio.sleep(0.12)
                assert deb_task.cancelled() and deb_hits["n"] == 0
                rt_store.clear()

                # Regression: ActionGuard 3-strike (all steps ok=True, 0% diff) -> Playbook recognizes had_stumble
                # regardless of plugin hook order and auto-learns `playbook_lesson`!
                cfg_3s = AppConfig()
                cfg_3s.agent.dry_run = False
                cfg_3s.agent.auto_capture_screen = False
                cfg_3s.agent.fast_burst_max_steps = 10
                cfg_3s.agent.post_action_settle_ms = 0
                cfg_3s.agent.coord_space = "pixel"
                cfg_3s.context.runs_dir = str(Path(pb_dir) / "runs_3s")
                cfg_3s.context.persistent_desktop_memory = False
                cfg_3s.context.restore_recent_memory = False

                static_jpeg = _make_jpeg_frame((50, 55, 65), 1)

                class _AllOkExecutor:
                    async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> ActionResult:
                        return ActionResult(command=cmd, ok=True, elapsed_ms=1.0)

                class _ThreeStrikeLearnLLM:
                    def __init__(self) -> None:
                        self.fast_n = 0
                        self.reflect_n = 0
                        self.reflect_prompts: list[str] = []
                        self.distill_prompts: list[str] = []
                        self.last_usage = {"prompt_tokens": 50, "completion_tokens": 8}
                        self.last_ttft_ms = 3.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.fast_n += 1
                        if self.reflect_n == 0:
                            yield f"click {100 + self.fast_n} 80\n"
                        else:
                            yield 'done "recovered after 3-strike"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        txt = str(messages[-1].get("content"))
                        if "Extract ONLY genuinely reusable cross-session desktop procedures" in txt:
                            self.distill_prompts.append(txt)
                            return LLMCallResult(
                                content=(
                                    '{"upsert": [{"scope": "app:wegame.exe", "tags": ["三连无变化", "双击"], '
                                    '"rule": "三连点击无变化时改用双击打开入口", "replace_id": ""}], '
                                    '"invalidate_ids": []}'
                                ),
                                reasoning_content="",
                                ttft_ms=3.0,
                                elapsed_ms=5.0,
                                usage={},
                            )
                        self.reflect_n += 1
                        self.reflect_prompts.append(txt)
                        if self.reflect_n == 1:
                            return LLMCallResult(
                                content='{"task_completed": false, "should_continue": true, "next_action_plan": "Use double_click"}',
                                reasoning_content="",
                                ttft_ms=3.0,
                                elapsed_ms=5.0,
                                usage={},
                            )
                        return LLMCallResult(
                            content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                            reasoning_content="",
                            ttft_ms=3.0,
                            elapsed_ms=5.0,
                            usage={},
                        )

                    async def aclose(self) -> None:
                        return None

                rt_3s = SkyDiveRuntime(
                    cfg_3s,
                    executor=_AllOkExecutor(),
                    frame_provider=lambda s: ScreenFrame(
                        jpeg_bytes=static_jpeg.jpeg_bytes,
                        width=320,
                        height=180,
                        seq=s,
                        ts=time.time() + 0.001,
                        display_bounds=(0, 0, 320, 180),
                        display_id="1",
                    ),
                    fresh_frame_provider=lambda s: ScreenFrame(
                        jpeg_bytes=static_jpeg.jpeg_bytes,
                        width=320,
                        height=180,
                        seq=s,
                        ts=time.time() + 0.001,
                        display_bounds=(0, 0, 320, 180),
                        display_id="1",
                    ),
                )
                rt_3s._store_captured_frame(static_jpeg, "init_3s")
                llm_3s = _ThreeStrikeLearnLLM()
                rt_3s.llm = llm_3s
                rt_3s.reflector.llm = llm_3s

                ws_emitted.clear()
                out_3s = await rt_3s.submit_text("打开三连测试图标", wait=True)
                await pb_plugin.wait_background_tasks(pb_bridge)
                assert out_3s["status"] == "completed"
                assert llm_3s.fast_n == 4 and llm_3s.reflect_n == 2
                assert all("playbook_lesson" not in p for p in llm_3s.reflect_prompts)
                assert len(llm_3s.distill_prompts) == 1, (
                    f"Playbook missed 3-strike distiller! distill_prompts={llm_3s.distill_prompts}"
                )
                learned_3s = [e for e in ws_emitted if e.get("type") == "playbook.learned"]
                assert len(learned_3s) == 1 and "双击打开入口" in learned_3s[0]["data"]["rule"]
                await rt_3s.aclose()

                # 15. Post-review functional regressions (S3, S4, S5, S6, M2, M3, M4, M5/M6, M7, M10)
                import types
                from plugins import playbook as pb_mod
                from plugins import dual_brain as db_mod
                from plugins import roi_zoom as rz_mod
                from os_backend import windows as win_be_mod

                # S6: normal deletion tasks must NOT match _USER_FORGET_RE; remove_by_query("a") removes 0
                assert pb_mod._USER_FORGET_RE.match("删除防火墙规则") is None
                assert pb_mod._USER_FORGET_RE.match("清除浏览器记忆") is None
                assert pb_mod._USER_FORGET_RE.match("删除 Outlook 里的垃圾邮件规则") is None
                assert pb_mod._USER_FORGET_RE.match("删除关于微信的经验") is not None
                assert pb_mod._USER_FORGET_RE.match("forget playbook wechat") is not None

                rt_store.clear()
                e_a = rt_store.add_or_update(rule="测试规则 Alpha", scope="app:alpha.exe", tags=["alpha"], source="user")
                assert e_a is not None
                assert rt_store.remove_by_query("a") == 0
                assert len(rt_store.entries) == 1

                # M3: mid-sentence "以后都" must NOT match _COMPOUND_USER_REMEMBER_RE
                assert pb_mod._COMPOUND_USER_REMEMBER_RE.search("把微信设置成以后都自动登录") is None
                assert pb_mod._COMPOUND_USER_REMEMBER_RE.search("记住：以后默认打开深色模式，现在帮我切换") is not None

                # M4: two long global rules must NOT starve app-specific rules when char budget is tight
                rt_store.clear()
                long_g1 = "全局规范一：" + ("保持窗口整洁且操作前核对当前界面标题与状态" * 4)
                long_g2 = "全局规范二：" + ("执行关键步骤前确认目标弹窗是否已完全加载" * 4)
                rt_store.add_or_update(rule=long_g1, scope="global", tags=["测试", "规范"], source="user")
                rt_store.add_or_update(rule=long_g2, scope="global", tags=["测试", "规范"], source="user")
                rt_store.add_or_update(rule="优先点击右上角设置齿轮", scope="app:target.exe", tags=["设置", "gear"], source="auto")
                snap_t = DesktopStateSnapshot(process_name="target.exe", window_title="Target 设置", open_windows=())
                hits_m4 = rt_store.retrieve_relevant(goal_text="打开测试规范里的设置", snap=snap_t, os_backend=pb_bridge.os_backend)
                assert any(e.scope == "app:target.exe" for e in hits_m4), f"Global rules starved app rule: {hits_m4}"

                # M7: process name in window title must NOT bypass sub-scenario filtering
                rt_store.clear()
                rt_store.add_or_update(rule="英雄联盟先点开始大乱斗", scope="app:wegame.exe", tags=["英雄联盟", "lol"], source="auto")
                snap_val = DesktopStateSnapshot(process_name="wegame.exe", window_title="WeGame - 无畏契约", open_windows=())
                hits_m7 = rt_store.retrieve_relevant(goal_text="启动无畏契约", snap=snap_val, os_backend=pb_bridge.os_backend)
                assert not hits_m7, f"Sub-scenario filter bypassed by process name in title: {hits_m7}"

                # M5/M6: _prefix_epoch bump from image pruning rescans surviving turns instead of wiping injected_ids
                class _FakeMem:
                    def __init__(self) -> None:
                        self._prefix_epoch = 1
                        self._turns = [types.SimpleNamespace(role="user", text="[Playbook Hints] [#pb_deadbeef 全局] kept")]

                fmem = _FakeMem()
                ws_m = pb_mod._get_window_state(fmem)
                ws_m.injected_ids.add("pb_deadbeef")
                fmem._prefix_epoch = 2
                ws_m2 = pb_mod._get_window_state(fmem)
                assert "pb_deadbeef" in ws_m2.injected_ids

                # S5: two consecutive user-stopped tasks must NOT increment fail_streak or delete auto entries
                rt_store.clear()
                e_stop = rt_store.add_or_update(rule="重要自动经验不要因停止被删", scope="app:wegame.exe", tags=["重要"], source="auto")
                assert e_stop is not None and e_stop.fail_streak == 0
                rt_cancel = SkyDiveRuntime(
                    cfg_3s,
                    executor=_AllOkExecutor(),
                    frame_provider=lambda s: static_jpeg,
                    fresh_frame_provider=lambda s: static_jpeg,
                )
                rt_cancel._store_captured_frame(static_jpeg, "init_c")

                class _StopNowLLM:
                    last_usage = {"prompt_tokens": 10, "completion_tokens": 2}
                    last_ttft_ms = 1.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        rt_cancel._cancel_event.set()
                        yield "click 50 50\n"

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        return LLMCallResult(content='{"task_completed": false, "should_continue": false, "next_action_plan": ""}', reasoning_content="", elapsed_ms=1.0, usage={})

                    async def aclose(self) -> None:
                        return None

                llm_stop = _StopNowLLM()
                rt_cancel.llm = llm_stop
                rt_cancel.reflector.llm = llm_stop
                for _attempt in range(2):
                    out_stop = await rt_cancel.submit_text("重要停止测试", wait=True)
                    await pb_plugin.wait_background_tasks(pb_bridge)
                    assert out_stop.get("status") in ("stopped", "cancelled"), out_stop
                assert any(e.id == e_stop.id and e.fail_streak == 0 for e in rt_store.entries), (
                    f"Stopped tasks penalized auto entry: {rt_store.entries}"
                )
                await rt_cancel.aclose()

                # M2: direct isolated JSON call rescues empty content using caller schema (not reflector 3-key schema)
                class _FakeResp:
                    def __init__(self, status_code: int, payload: dict[str, Any]) -> None:
                        self.status_code = status_code
                        self._payload = payload
                        self.text = json.dumps(payload)

                    def json(self) -> dict[str, Any]:
                        return self._payload

                class _ThinkingMockClient:
                    def __init__(self) -> None:
                        self.calls: list[dict[str, Any]] = []

                    async def post(self, url: str, headers: dict[str, Any], json: dict[str, Any]) -> _FakeResp:
                        self.calls.append(json)
                        if len(self.calls) == 1:
                            return _FakeResp(200, {"choices": [{"message": {"content": "", "reasoning_content": "should emit upsert=[]"}}], "usage": {}})
                        return _FakeResp(200, {"choices": [{"message": {"content": '{"upsert": [], "invalidate_ids": []}'}}], "usage": {}})

                class _DirectMockLLM:
                    def __init__(self) -> None:
                        self.cfg = types.SimpleNamespace(reflect_reasoning_effort="low", reflect_max_tokens=512, dialect="openai", model="o3-mini")
                        self._client = _ThinkingMockClient()
                        self._omit_temperature = False

                    def _is_kimi_endpoint(self) -> bool:
                        return False

                    def _endpoint(self) -> str:
                        return "https://api.example/v1/chat/completions"

                    def _headers(self) -> dict[str, str]:
                        return {}

                    def build_fast_action_payload(self, msgs: list[dict[str, Any]]) -> dict[str, Any]:
                        return {"model": self.cfg.model, "messages": msgs, "stream": True}

                    def build_low_reflect_payload(self, msgs: list[dict[str, Any]]) -> dict[str, Any]:
                        return {"model": self.cfg.model, "messages": msgs, "max_tokens": self.cfg.reflect_max_tokens}

                    def for_session(self, sid: str) -> "_DirectMockLLM":
                        return self

                dm = _DirectMockLLM()
                res_m2 = await db_mod.invoke_isolated_json_llm(
                    dm,
                    [{"role": "user", "content": 'Return JSON {"upsert": [], "invalidate_ids": []}'}],
                    reasoning_effort="low",
                )
                assert res_m2 is not None and '"upsert"' in res_m2.content
                assert len(dm._client.calls) == 2
                rescue_txt = str(dm._client.calls[1]["messages"][-1]["content"])
                assert "task_completed" not in rescue_txt and "requested by the user prompt" in rescue_txt

                # S3 & S4: mouse_up releases held button on guard error; _dispatch_raw allows KEYEVENTF_KEYUP
                if sys.platform == "win32":
                    orig_fg = win_be_mod.is_foreground_playfast_window
                    orig_pt = win_be_mod.is_point_on_playfast_window
                    try:
                        win_be_mod.is_foreground_playfast_window = lambda: True
                        win_be_mod.is_point_on_playfast_window = lambda x, y: True
                        sent_events: list[int] = []

                        class _FakeProxy:
                            def send_inputs(self, batch: list[Any]) -> None:
                                for it in batch:
                                    if int(getattr(it, "type", -1)) == 0:
                                        sent_events.append(int(it.u.mi.dwFlags))
                                    elif int(getattr(it, "type", -1)) == 1:
                                        sent_events.append(int(it.u.ki.dwFlags) | 0x10000)

                        ex_s = win_be_mod.create_playfast_windows_executor(
                            input_proxy=_FakeProxy(),
                            display_target="auto",
                            protect_self=True,
                        )
                        # KEYUP must pass even when Playfast is foreground (S4)
                        ex_s._dispatch_raw([ex_s._vk_input(0x12, up=True)])
                        assert any((ev & 0x10002) == 0x10002 for ev in sent_events)
                        # KEYDOWN must be blocked
                        blocked_kd = False
                        try:
                            ex_s._dispatch_raw([ex_s._vk_input(0x12, up=False)])
                        except win_be_mod.PlayfastSelfProtectionError:
                            blocked_kd = True
                        assert blocked_kd

                        # mouse_up targeting Playfast window must still emit LEFTUP and unmark held (S3)
                        sent_events.clear()
                        ex_s._mark_held("left")
                        fr_s = ScreenFrame(
                            jpeg_bytes=static_jpeg.jpeg_bytes,
                            width=320,
                            height=180,
                            seq=1,
                            ts=time.time(),
                            display_bounds=None,
                            display_id=None,
                        )
                        raised_up = False
                        try:
                            ex_s._exec_win32_sync(ActionCommand(verb="mouse_up", args={"x": 10, "y": 10}, raw="mouse_up 10 10"), fr_s)
                        except win_be_mod.PlayfastSelfProtectionError:
                            raised_up = True
                        assert raised_up
                        assert 0x0004 in sent_events, f"LEFTUP not emitted on guarded mouse_up: {sent_events}"
                        assert not ex_s.held_buttons_snapshot(), "left button stayed marked held after mouse_up error"
                    finally:
                        win_be_mod.is_foreground_playfast_window = orig_fg
                        win_be_mod.is_point_on_playfast_window = orig_pt

                # M10: win_desktop._patched_annotate_pointer_marker forwards ROI action frame to proxy_cmd
                roi_fr = ScreenFrame(
                    jpeg_bytes=static_jpeg.jpeg_bytes,
                    width=100,
                    height=100,
                    seq=9,
                    ts=time.time(),
                    display_bounds=(100, 100, 200, 200),
                    display_id="1",
                )
                full_fr = ScreenFrame(
                    jpeg_bytes=static_jpeg.jpeg_bytes,
                    width=400,
                    height=400,
                    seq=10,
                    ts=time.time(),
                    display_bounds=(0, 0, 400, 400),
                    display_id="1",
                )
                lp_cmd = ActionCommand(verb="long_press", args={"x": 50, "y": 50}, raw="long_press 50 50")
                rz_mod.record_cmd_action_frame(lp_cmd, roi_fr)
                lp_res = ActionResult(command=lp_cmd, ok=True, elapsed_ms=1.0)
                _, marker_xy = SkyDiveRuntime._annotate_pointer_marker(full_fr, [lp_res], coord_space="pixel")
                assert marker_xy is not None and 180 <= marker_xy[0] <= 220 and 180 <= marker_xy[1] <= 220, (
                    f"ROI crosshair remap lost for long_press: marker_xy={marker_xy}"
                )

                # 16. Low-priority hardening regressions (ROI display lock, PID creation-time cache, >256KB RPC 502)
                # 16a. Multi-monitor ROI lock preserves source display_id even when user_display_target == "auto"
                roi_bridge = hb.HostBridge.__new__(hb.HostBridge)
                roi_bridge.os_backend = pb_bridge.os_backend
                roi_bridge.user_display_target = "auto"
                roi_bridge.playfast_display = ""
                roi_bridge.latest_monitor_bounds = (0, 0, 1920, 1080)
                roi_bridge.latest_frame = ScreenFrame(
                    jpeg_bytes=static_jpeg.jpeg_bytes,
                    width=1920,
                    height=1080,
                    seq=1,
                    ts=time.time(),
                    display_bounds=(0, 0, 1920, 1080),
                    display_id="1",
                )
                roi_bridge.active_roi = None
                roi_bridge.active_roi_display_target = ""
                roi_bridge._roi_exit_pending_at = 0.0
                roi_bridge.screen_capture = types.SimpleNamespace(reset=lambda: None)
                handled_z, ok_z, err_z = await rz_mod.RoiZoomPlugin().on_wire_command(
                    roi_bridge, ActionCommand(verb="zoom", args={"x": 500, "y": 400}, raw="zoom 500 400"), {}
                )
                assert handled_z and ok_z and err_z is None
                assert roi_bridge.effective_roi_display_target() == "1", roi_bridge.active_roi_display_target
                roi_bridge._reset_roi_state()
                assert roi_bridge.active_roi_display_target == ""

                # 16b. _PID_EXE_CACHE validates process creation time so recycled PIDs cannot return stale exe names
                if sys.platform == "win32":
                    _, k32_p, _, _, _ = win_be_mod._get_win32_probe_dlls()
                    my_pid = os.getpid()
                    real_exe = win_be_mod._lookup_pid_exe_name(k32_p, my_pid)
                    assert real_exe and real_exe.lower().endswith(".exe"), real_exe
                    with win_be_mod._PID_CACHE_LOCK:
                        assert my_pid in win_be_mod._PID_EXE_CACHE
                        win_be_mod._PID_EXE_CACHE[my_pid] = (12345, "stale_reused.exe")
                    refreshed_exe = win_be_mod._lookup_pid_exe_name(k32_p, my_pid)
                    assert refreshed_exe == real_exe, f"Stale PID cache returned {refreshed_exe}"

                # 16c. Oversized (>256 KB) RPC response emits compact status=502 error instead of dropping silently
                rpc_sent: list[tuple[int, dict[str, Any]]] = []

                class _SizeCheckingWriter:
                    def send_json(self, kind: int, obj: Any) -> bool:
                        raw = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
                        if len(raw) > hb.MAX_PAYLOAD:
                            return False
                        rpc_sent.append((kind, obj))
                        return True

                class _HugeResp:
                    status_code = 200
                    text = ""

                    def json(self) -> dict[str, Any]:
                        return {"blob": "x" * (hb.MAX_PAYLOAD + 1024)}

                class _HugeRpcClient:
                    async def get(self, path: str) -> _HugeResp:
                        return _HugeResp()

                rpc_bridge = hb.HostBridge.__new__(hb.HostBridge)
                rpc_bridge.writer = _SizeCheckingWriter()
                rpc_bridge.rpc_client = _HugeRpcClient()
                await rpc_bridge.handle_rpc(json.dumps({"id": 77, "method": "GET", "path": "/v1/huge"}).encode("utf-8"))
                assert len(rpc_sent) == 1
                assert rpc_sent[0][0] == hb.MSG_RPC_RESPONSE
                assert rpc_sent[0][1]["id"] == 77 and rpc_sent[0][1]["status"] == 502
                assert rpc_sent[0][1]["body"]["error"] == "rpc_response_too_large"

                # 17. VAD/ASR memory & CPU explosion guards (lazy prewarm, bounded VAD, clamped ASR, lazy Silero)
                import plugins.runtime_guards as rg_mod
                import skydive_agent.audio.asr as asr_mod
                import skydive_agent.audio.vad as vad_mod
                from skydive_agent.config import ASRConfig, VADConfig

                # 17a. Lazy local ASR prewarm skips loading until voice/audio activates it.
                loaded_calls: list[int] = []
                local_asr = asr_mod.LocalSenseVoiceASR(ASRConfig(mode="local"), auto_download=False)
                local_asr._ensure_loaded_sync = lambda: loaded_calls.append(1) or object()
                dyn_asr = asr_mod.DynamicASR(ASRConfig(mode="local"), local_asr=local_asr)
                await dyn_asr.prewarm()
                await local_asr.prewarm()
                assert loaded_calls == [], f"Expected lazy prewarm to defer SenseVoice load, got {loaded_calls}"

                fake_voice_bridge = types.SimpleNamespace(
                    app=types.SimpleNamespace(state=types.SimpleNamespace(runtime=types.SimpleNamespace(asr=dyn_asr))),
                    session=types.SimpleNamespace(runtime=types.SimpleNamespace(asr=dyn_asr)),
                    _pf_voice_activated=False,
                )
                consumed = await rg_mod.RuntimeGuardsPlugin().on_client_ws_message(
                    fake_voice_bridge, "live.start", {}, '{"type":"live.start","data":{}}'
                )
                assert consumed is False
                assert fake_voice_bridge._pf_voice_activated is True
                await dyn_asr.prewarm()
                assert len(loaded_calls) == 1, f"Expected prewarm after live.start, got {loaded_calls}"

                # 17b. EnergyVAD and SileroVAD cap utterance duration at MAX_VAD_UTTERANCE_MS and suppress partials > MAX_VAD_PARTIAL_MS.
                loud_1s = (b"\x00\x30") * 16000  # 1s of loud 16kHz PCM16 (~-8 dBFS)
                evad = vad_mod.EnergyVAD(VADConfig(backend="energy", sample_rate=16000, speech_dbfs=-50.0))
                evad_events: list[Any] = []
                for _ in range(30):
                    evad_events.extend(evad.feed(loud_1s))
                evad_ends = [e for e in evad_events if e.kind == "speech_end"]
                evad_partials = [e for e in evad_events if e.kind == "speech_partial"]
                assert len(evad_ends) >= 1, "Expected EnergyVAD to force-flush continuous speech at MAX_VAD_UTTERANCE_MS"
                assert all(e.duration_ms <= rg_mod.MAX_VAD_UTTERANCE_MS + 1050.0 for e in evad_ends)
                assert all(e.duration_ms <= rg_mod.MAX_VAD_PARTIAL_MS + 1.0 for e in evad_partials), (
                    f"Partial exceeded cap: {[e.duration_ms for e in evad_partials[-3:]]}"
                )

                svad = vad_mod.SileroVAD(VADConfig(backend="silero", sample_rate=16000), prob_fn=lambda _w: 0.99)
                svad_events = svad.feed(loud_1s * 30)  # Single 30s oversized feed must still segment!
                svad_ends = [e for e in svad_events if e.kind == "speech_end"]
                svad_partials = [e for e in svad_events if e.kind == "speech_partial"]
                assert len(svad_ends) >= 1, "Expected SileroVAD to segment single oversized continuous feed"
                assert all(e.duration_ms <= rg_mod.MAX_VAD_UTTERANCE_MS + 1050.0 for e in svad_ends)
                assert all(e.duration_ms <= rg_mod.MAX_VAD_PARTIAL_MS + 1.0 for e in svad_partials)

                # 17c. LocalSenseVoiceASR._transcribe_sync clamps oversized (>30s) audio before decoding.
                seen_sample_counts: list[int] = []

                class _FakeStream:
                    def __init__(self) -> None:
                        self.result = types.SimpleNamespace(text="ok")

                    def accept_waveform(self, rate: int, samples: Any) -> None:
                        seen_sample_counts.append(int(len(samples)))

                class _FakeRec:
                    def create_stream(self) -> _FakeStream:
                        return _FakeStream()

                    def decode_stream(self, stream: _FakeStream) -> None:
                        pass

                clamp_asr = asr_mod.LocalSenseVoiceASR(ASRConfig(mode="local"), auto_download=False)
                clamp_asr._ensure_loaded_sync = lambda: _FakeRec()
                out_txt = clamp_asr._transcribe_sync(b"\x01\x00" * (16000 * 120), 16000)
                assert out_txt == "ok"
                assert seen_sample_counts == [int(16000 * rg_mod.MAX_LOCAL_ASR_SECONDS)], seen_sample_counts

                # 17d. _LazySileroScorer defers init until score(), uses sherpa_onnx.VadModel with 64-sample context.
                sherpa_calls: list[int] = []
                sherpa_resets: list[int] = []

                class _FakeSherpaVadModel:
                    def window_size(self) -> int:
                        return 576

                    def is_speech(self, inp: Any) -> bool:
                        sherpa_calls.append(int(len(inp)))
                        return float(inp[-1]) > 0.1

                    def reset(self) -> None:
                        sherpa_resets.append(1)

                fake_sherpa_mod = types.SimpleNamespace(
                    SileroVadModelConfig=lambda **kw: kw,
                    VadModelConfig=lambda **kw: kw,
                    VadModel=types.SimpleNamespace(create=lambda _cfg: _FakeSherpaVadModel()),
                )

                def _failing_ort(_path: Any, _sr: int) -> Any:
                    raise ModuleNotFoundError("No module named 'onnxruntime'")

                lazy_cls = rg_mod._make_lazy_silero_scorer_cls(_failing_ort, vad_mod.rms_dbfs)
                scorer = lazy_cls(Path("silero_vad.onnx"), 16000)
                assert scorer._initialized is False
                prev_sherpa = sys.modules.get("sherpa_onnx")
                sys.modules["sherpa_onnx"] = fake_sherpa_mod  # type: ignore[assignment]
                try:
                    p_quiet = scorer.score(b"\x00\x00" * 512)
                    p_loud = scorer.score(b"\x00\x30" * 512)
                    scorer.reset_states()
                finally:
                    if prev_sherpa is None:
                        sys.modules.pop("sherpa_onnx", None)
                    else:
                        sys.modules["sherpa_onnx"] = prev_sherpa
                assert scorer._backend == "sherpa"
                assert sherpa_calls == [576, 576], sherpa_calls
                assert p_quiet == 0.0 and p_loud == 1.0
                assert len(sherpa_resets) == 1
            finally:
                pb_plugin.on_bridge_stop(pb_bridge)
                hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_mgr_b

    asyncio.run(_run_dual_brain_and_playbook_suite())

    print("test_host_bridge: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
