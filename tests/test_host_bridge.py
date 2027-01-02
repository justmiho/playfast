"""End-to-end integration test for agent/miniskydive/host_bridge.py against unmodified upstream."""
from __future__ import annotations

import atexit
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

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
    bridge = root / "agent" / "miniskydive" / "host_bridge.py"
    upstream = root / "third_party" / "miniskydive" / "src"

    sub_tmp = tempfile.TemporaryDirectory(prefix="pf_bridge_sub_")
    atexit.register(sub_tmp.cleanup)
    # Sandbox the main test process too so in-process HostBridge/PlaybookPlugin runs
    # never touch the developer's real %LOCALAPPDATA%\Playfast\agent_playbook.json.
    os.environ["LOCALAPPDATA"] = sub_tmp.name
    os.environ["APPDATA"] = sub_tmp.name
    os.environ["XDG_DATA_HOME"] = sub_tmp.name
    sub_env = {
        **os.environ,
        "LOCALAPPDATA": sub_tmp.name,
        "APPDATA": sub_tmp.name,
        "XDG_DATA_HOME": sub_tmp.name,
    }
    proc = subprocess.Popen(
        [sys.executable, "-u", str(bridge), "--upstream", str(upstream)],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=sub_env,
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
        env=sub_env,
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
                assert "right_click" not in win_prompt, "Redundant verb: right_click should NOT be in System Prompt"
                assert "click X Y [left|right|middle] [MS]" in win_prompt
                assert "drag X1 Y1 X2 Y2 [left|right|middle]" in win_prompt
                assert "mouse_down" not in win_prompt, "Prompt bloat: mouse_down should NOT be in System Prompt"
                assert "mouse_up" not in win_prompt, "Prompt bloat: mouse_up should NOT be in System Prompt"

                import skydive_agent.llm.realtime_bridge as realtime_mod
                rt_prompt = realtime_mod.build_realtime_system_prompt()
                assert "right_click" not in rt_prompt, "Redundant verb: right_click should NOT be in Realtime Prompt"
                assert "click X Y [left|right|middle] [MS]" in rt_prompt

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
                assert timed_click is not None and timed_click.verb == "click" and timed_click.args == {"x": 512, "y": 288, "button": "right", "ms": 160}
                legacy_rc = parse_action_line("right_click 512 288")
                assert legacy_rc is not None and legacy_rc.verb == "click" and legacy_rc.args == {"x": 512, "y": 288, "button": "right"}
                legacy_rc_timed = parse_action_line("right_click 512 288 180")
                assert legacy_rc_timed is not None and legacy_rc_timed.verb == "click" and legacy_rc_timed.args == {"x": 512, "y": 288, "button": "right", "ms": 180}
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
                env=sub_env,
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
        "memory_compaction",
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

            k32.CreateMutexW.argtypes = [wt.LPVOID, wt.BOOL, wt.LPCWSTR]
            k32.CreateMutexW.restype = wt.HANDLE
            k32.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
            k32.WaitForSingleObject.restype = wt.DWORD
            k32.ReleaseMutex.argtypes = [wt.HANDLE]
            k32.ReleaseMutex.restype = wt.BOOL
            k32.CloseHandle.argtypes = [wt.HANDLE]
            k32.CloseHandle.restype = wt.BOOL
            mouse_mtx = k32.CreateMutexW(None, False, "Local\\PlayfastRealOsMouseTestMutex")
            mtx_held = bool(mouse_mtx) and k32.WaitForSingleObject(mouse_mtx, 60000) in (0x00000000, 0x00000080)
            test_hwnd = 0
            wt_thread = None
            try:
                u32.GetCursorPos(ctypes.byref(orig_pt))
                wt_thread = threading.Thread(target=_win_thread, daemon=True)
                wt_thread.start()
                ready_ev.wait(timeout=5.0)
                assert hwnd_holder and hwnd_holder[0], "Failed to create real Win32 test window"
                test_hwnd = hwnd_holder[0]
                time.sleep(0.05)
                for _attempt in range(3):
                    try:
                        asyncio.run(_run_real_os_mouse_suite())
                        break
                    except AssertionError:
                        active_os.release_held_inputs(real_ex)
                        with wm_lock:
                            wm_events.clear()
                        if _attempt == 2:
                            raise
                        time.sleep(0.25)
            finally:
                active_os.release_held_inputs(real_ex)
                if test_hwnd:
                    u32.PostMessageW(test_hwnd, WM_CLOSE, 0, 0)
                if wt_thread is not None:
                    wt_thread.join(timeout=3.0)
                u32.SetCursorPos(orig_pt.x, orig_pt.y)
                if mtx_held and mouse_mtx:
                    k32.ReleaseMutex(mouse_mtx)
                if mouse_mtx:
                    k32.CloseHandle(mouse_mtx)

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
        had_orig_clip_formats = False
        clipboard_accessible = bool(_clip_u32.OpenClipboard(None))
        clipboard_open_err = 0 if clipboard_accessible else _ct.get_last_error()
        if clipboard_accessible:
            try:
                had_orig_clip_formats = _clip_u32.CountClipboardFormats() > 0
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
            if clipboard_accessible:
                assert active_os.paste_text_via_clipboard(test_clip_str) is True
            elif clipboard_open_err == 5:  # ERROR_ACCESS_DENIED (locked desktop / UI-restricted job)
                assert active_os.paste_text_via_clipboard(test_clip_str) is False
            else:
                assert active_os.paste_text_via_clipboard(test_clip_str) is True
        finally:
            if had_orig_clip_text and orig_clip_text is not None:
                active_os.paste_text_via_clipboard(orig_clip_text)
            elif not had_orig_clip_formats and _clip_u32.OpenClipboard(None):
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

                # 16a-2. Multi-monitor "auto" mode ROI click must NOT falsely fail with display_mismatch
                # when the physical cursor wandered onto display "2" after zooming display "1".
                class _DualMonBackend:
                    def resolve_display(self, target: str) -> dict[str, Any]:
                        if str(target).strip() == "1":
                            return {"id": "1", "left": 0, "top": 0, "width": 1920, "height": 1080}
                        # "auto" or "2" resolves to left monitor
                        return {"id": "2", "left": -1920, "top": 0, "width": 1920, "height": 1080}

                dual_be = _DualMonBackend()
                zoomed_bounds = (200, 150, 730, 562)
                rz_mod.register_roi_bounds(zoomed_bounds, (0, 0, 1920, 1080), display_id="1")
                zoomed_fr = ScreenFrame(
                    jpeg_bytes=static_jpeg.jpeg_bytes,
                    width=730,
                    height=562,
                    seq=2,
                    ts=time.time(),
                    display_bounds=zoomed_bounds,
                    display_id="1",
                )
                san_fr, san_err = rz_mod.sanitize_roi_exec_frame(zoomed_fr, "auto", dual_be)
                assert san_err is None and san_fr.display_id == "", f"Unexpected auto-mode ROI mismatch: {san_err}"
                # Explicit pinned display "2" must still reject display "1" ROI frame
                _, pin_err = rz_mod.sanitize_roi_exec_frame(zoomed_fr, "2", dual_be)
                assert pin_err == "display_mismatch", f"Expected explicit display_mismatch, got {pin_err}"

                # 16a-3. 4K default point-zoom expands to 1280x800 (true 1:1 without claustrophobic 960x600 cap)
                roi_4k = rz_mod.compute_roi_bounds({"x": 1920, "y": 1080}, None, (0, 0, 3840, 2160))
                assert roi_4k[2] == 1280 and roi_4k[3] == 800, f"Unexpected 4K point-zoom bounds: {roi_4k}"

                # 16a-4. get_cmd_action_frame checks object identity (never leaks across recycled ids)
                c_orig = ActionCommand(verb="click", args={"x": 10, "y": 10}, raw="click 10 10")
                c_other = ActionCommand(verb="click", args={"x": 20, "y": 20}, raw="click 20 20")
                rz_mod.record_cmd_action_frame(c_orig, zoomed_fr)
                assert rz_mod.get_cmd_action_frame(c_orig) is zoomed_fr
                assert rz_mod.get_cmd_action_frame(c_other) is None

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

                # 18. External editor hot-reload (`st_mtime_ns` / `st_size`) & invalid-JSON overwrite protection.
                with tempfile.TemporaryDirectory() as td_ext:
                    ext_pb_path = Path(td_ext) / "external_edit_playbook.json"
                    ext_store = pb_mod.PlaybookStore(ext_pb_path)
                    e_init = ext_store.add_or_update(rule="初始规则：点击右上角齿轮打开设置", scope="global", source="user")
                    assert e_init is not None and len(ext_store.entries) == 1

                    # User manually edits agent_playbook.json in an external editor (adds a 2nd entry & updates rule 1).
                    ext_raw = json.loads(ext_pb_path.read_text(encoding="utf-8"))
                    ext_raw["entries"][0]["rule"] = "外部手动修改：双击托盘图标打开主窗口"
                    ext_raw["entries"].append({
                        "id": "pb_manual02",
                        "scope": "app:code.exe",
                        "tags": ["vscode"],
                        "rule": "用 Ctrl+Shift+P 打开命令面板",
                        "source": "user",
                        "fail_streak": 0,
                        "hit_count": 0,
                        "created_at": time.time(),
                        "last_used_at": time.time(),
                        "referenced_paths": [],
                    })
                    ext_pb_path.write_text(json.dumps(ext_raw, ensure_ascii=False, indent=2), encoding="utf-8")
                    os.utime(ext_pb_path, ns=(time.time_ns() + 5_000_000, time.time_ns() + 5_000_000))

                    # Next store access automatically reloads external edits before adding new rules (zero clobber!).
                    ext_store.add_or_update(rule="AI新增规则：导出前先保存工程", scope="app:blender.exe", source="auto")
                    assert len(ext_store.entries) == 3, ext_store.entries
                    rules_set = {e.rule for e in ext_store.entries}
                    assert "外部手动修改：双击托盘图标打开主窗口" in rules_set
                    assert "用 Ctrl+Shift+P 打开命令面板" in rules_set
                    assert "AI新增规则：导出前先保存工程" in rules_set

                    # Temporarily malformed JSON during manual save must NOT be overwritten by background save().
                    broken_text = "{ invalid json while user is typing"
                    ext_pb_path.write_text(broken_text, encoding="utf-8")
                    os.utime(ext_pb_path, ns=(time.time_ns() + 10_000_000, time.time_ns() + 10_000_000))
                    ext_store.ensure_loaded()
                    assert ext_store._external_parse_error is True
                    ext_store.save()
                    assert ext_pb_path.read_text(encoding="utf-8") == broken_text
            finally:
                pb_plugin.on_bridge_stop(pb_bridge)
                hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_mgr_b

        # 15. Unified Multi-Protocol (`openai_completions` / `openai_responses` / `anthropic_messages`) &
        #     Domestic Thinking-Dialect Engine + Symmetrical Two-Slot Reasoning Control + 400 Recovery
        import httpx
        from plugins.llm_dialect import (
            build_slot_payload,
            classify_recoverable_400,
            infer_model_thinking_spec,
            parse_non_stream_response,
            resolve_wire_endpoint,
        )
        from skydive_agent.config import LLMConfig
        from skydive_agent.context.memory import SharedKVCacheMemory32K
        from skydive_agent.llm.client import UnifiedDualModeLLM

        # 15a. DeepSeek behind custom commercial gateway (`aihub.example.com`) MUST emit `thinking: {"type": "disabled"}`
        #      instead of vLLM-only `chat_template_kwargs`, and scale `max_tokens` when fast slot enables thinking.
        ds_spec = infer_model_thinking_spec(
            "tencent-deepseek-v4.1-flash-1214",
            "https://aihub.example.com/v1",
            protocol="deepseek",
            thinking_format="auto",
        )
        assert ds_spec.thinking_format == "deepseek" and ds_spec.supports_disable is True
        ds_fast_off = build_slot_payload(
            model="tencent-deepseek-v4.1-flash-1214",
            base_url="https://aihub.example.com/v1",
            messages=[{"role": "user", "content": "click"}],
            stream=True,
            base_max_tokens=512,
            temperature=0.1,
            omit_temperature=False,
            json_mode=False,
            spec=ds_spec,
            requested_effort="disabled",
        )
        assert ds_fast_off.get("thinking") == {"type": "disabled"}, ds_fast_off
        assert "chat_template_kwargs" not in ds_fast_off and "reasoning_effort" not in ds_fast_off
        assert ds_fast_off["max_tokens"] == 512

        ds_fast_low = build_slot_payload(
            model="tencent-deepseek-v4.1-flash-1214",
            base_url="https://aihub.example.com/v1",
            messages=[{"role": "user", "content": "think slightly"}],
            stream=True,
            base_max_tokens=512,
            temperature=0.1,
            omit_temperature=False,
            json_mode=False,
            spec=ds_spec,
            requested_effort="low",
        )
        assert ds_fast_low.get("thinking") == {"type": "enabled"}
        assert ds_fast_low.get("reasoning_effort") == "low"
        assert ds_fast_low["max_tokens"] >= 1536, "Thinking-enabled fast slot must expand max_tokens to prevent CoT truncation!"

        # 15b. Qwen DashScope (`enable_thinking`), GLM-5.3 forced thinking (clamp disabled -> low), GLM-5.2 hybrid, MiniMax M3.1
        qwen_spec = infer_model_thinking_spec("qwen3.6-plus", "https://aihub.example.com/v1")
        assert qwen_spec.thinking_format == "qwen" and qwen_spec.supports_disable is True
        qwen_off = build_slot_payload(
            model="qwen3.6-plus",
            base_url="https://aihub.example.com/v1",
            messages=[{"role": "user", "content": "hi"}],
            stream=True,
            base_max_tokens=512,
            temperature=0.1,
            omit_temperature=False,
            json_mode=False,
            spec=qwen_spec,
            requested_effort="disabled",
        )
        assert qwen_off.get("enable_thinking") is False and "thinking" not in qwen_off

        glm53_spec = infer_model_thinking_spec("glm-5.3-flash", "https://open.bigmodel.cn/api/paas/v4")
        assert glm53_spec.supports_disable is False
        glm53_clamped = build_slot_payload(
            model="glm-5.3-flash",
            base_url="https://open.bigmodel.cn/api/paas/v4",
            messages=[{"role": "user", "content": "hi"}],
            stream=True,
            base_max_tokens=512,
            temperature=0.1,
            omit_temperature=False,
            json_mode=False,
            spec=glm53_spec,
            requested_effort="disabled",
        )
        assert "thinking" not in glm53_clamped and glm53_clamped.get("reasoning_effort") == "low"
        assert glm53_clamped["max_tokens"] >= 1536

        mm_spec = infer_model_thinking_spec("MiniMax-M3.1-Flash", "https://api.minimax.io/v1")
        assert mm_spec.supports_disable is False

        # 15b2. Audit regressions:
        #  - Non-thinking model rejecting `enable_thinking: false` must strip param (NEVER force_min_thinking!)
        rec_strip = classify_recoverable_400(
            400,
            '{"error":{"code":"invalid_parameter_error","message":"This model does not support parameter enable_thinking"}}',
            {"model": "custom-vl", "enable_thinking": False},
        )
        assert rec_strip == ("strip_param", "enable_thinking"), rec_strip
        rec_strip_eff = classify_recoverable_400(
            400,
            '{"error":{"code":"invalid_parameter","message":"reasoning_effort is not supported for this model"}}',
            {"model": "custom-vl", "reasoning_effort": "none"},
        )
        assert rec_strip_eff == ("strip_param", "reasoning_effort"), rec_strip_eff
        rec_force = classify_recoverable_400(
            400,
            '{"error":{"code":2013,"message":"invalid_parameter: model requires adaptive thinking, disabled is not supported"}}',
            {"model": "MiniMax-M4", "thinking": {"type": "disabled"}},
        )
        assert rec_force == ("force_min_thinking", "low"), rec_force

        #  - Closed cloud-only models behind local/LAN OneAPI/LiteLLM proxy must NOT be forced into `vllm`
        lan_gpt4o = infer_model_thinking_spec("gpt-4o", "http://192.168.1.50:3000/v1")
        assert lan_gpt4o.thinking_format == "none" and not lan_gpt4o.supports_thinking
        lan_glm53 = infer_model_thinking_spec("glm-5.3-flash", "http://127.0.0.1:3000/v1")
        assert lan_glm53.thinking_format == "openai" and not lan_glm53.supports_disable
        lan_vllm_open = infer_model_thinking_spec("qwen-fast", "http://192.168.1.50:8000/v1")
        assert lan_vllm_open.thinking_format == "vllm"

        #  - Bare-domain endpoints without `/v1` align with `/v1/models`
        assert resolve_wire_endpoint("https://my-claude-relay.example.com", "anthropic_messages") == (
            "https://my-claude-relay.example.com/v1/messages"
        )
        assert resolve_wire_endpoint("https://api.openai.com", "openai_responses") == (
            "https://api.openai.com/v1/responses"
        )
        #  - Multi-item Responses output concatenates all message blocks
        multi_txt, _, multi_u = parse_non_stream_response(
            {
                "output": [
                    {"type": "message", "content": [{"type": "output_text", "text": "part1 "}]},
                    {"type": "message", "content": [{"type": "output_text", "text": "part2"}]},
                ],
                "usage": {"input_tokens": 140, "output_tokens": 12, "input_tokens_details": {"cached_tokens": 100}},
            },
            "openai_responses",
        )
        assert multi_txt == "part1 part2"
        assert multi_u["prompt_tokens"] == 140 and multi_u["prompt_tokens_details"]["cached_tokens"] == 100

        # 15c. OpenAI Responses API (`/v1/responses`) streaming & reflection + Anthropic Messages (`/v1/messages`)
        seen_wire: list[tuple[str, dict[str, Any], dict[str, str]]] = []

        def _mock_handler(request: httpx.Request) -> httpx.Response:
            if request.url.path.endswith("/_dedup_health"):
                return httpx.Response(200, json={"image_dedup": True})
            if request.url.path.endswith("/models"):
                seen_wire.append((str(request.url), {}, dict(request.headers)))
                return httpx.Response(200, json={"data": [{"id": "claude-sonnet-5-6", "max_model_len": 200000}]})
            body = json.loads(request.content.decode("utf-8"))
            seen_wire.append((str(request.url), body, dict(request.headers)))
            path = request.url.path
            if path.endswith("/responses"):
                if body.get("stream"):
                    sse = (
                        'data: {"type":"response.output_text.delta","delta":"right_click 640 520\\n"}\n\n'
                        'data: {"type":"response.completed","response":{"usage":{"input_tokens":120,"output_tokens":10}}}\n\n'
                    )
                    return httpx.Response(200, text=sse, headers={"content-type": "text/event-stream"})
                return httpx.Response(
                    200,
                    json={
                        "output": [
                            {"type": "reasoning", "summary": [{"type": "summary_text", "text": "plan loot orb"}]},
                            {
                                "type": "message",
                                "content": [
                                    {
                                        "type": "output_text",
                                        "text": '{"task_completed":false,"should_continue":true,"next_action_plan":"right_click orb"}',
                                    }
                                ],
                            },
                        ],
                        "usage": {"input_tokens": 200, "output_tokens": 45},
                    },
                )
            if path.endswith("/messages"):
                if body.get("stream"):
                    sse = (
                        'data: {"type":"message_start","message":{"usage":{"input_tokens":88,"cache_creation_input_tokens":12,"cache_read_input_tokens":200}}}\n\n'
                        'data: {"type":"content_block_delta","delta":{"type":"text_delta","text":"press f\\n"}}\n\n'
                        'data: {"type":"message_delta","usage":{"output_tokens":7}}\n\n'
                    )
                    return httpx.Response(200, text=sse, headers={"content-type": "text/event-stream"})
                return httpx.Response(
                    200,
                    json={
                        "content": [
                            {"type": "thinking", "thinking": "claude adaptive reasoning"},
                            {
                                "type": "text",
                                "text": '{"task_completed":true,"should_continue":false,"next_action_plan":""}',
                            },
                        ],
                        "usage": {"input_tokens": 110, "output_tokens": 30},
                    },
                )
            # Unknown renamed model on `/chat/completions` rejecting `reasoning_effort="none"` once -> 400 recovery
            if body.get("reasoning_effort") == "none":
                return httpx.Response(400, text='{"error":{"message":"model requires adaptive thinking; invalid value: \'none\'"}}')
            sse = 'data: {"choices":[{"delta":{"content":"press d\\n"}}],"usage":{"prompt_tokens":50,"completion_tokens":5}}\n\n'
            return httpx.Response(200, text=sse, headers={"content-type": "text/event-stream"})

        mock_http = httpx.AsyncClient(transport=httpx.MockTransport(_mock_handler))
        try:
            # OpenAI Responses slot
            resp_cfg = LLMConfig(
                dialect="openai_responses",
                base_url="https://api.openai.com/v1",
                model="gpt-5.4",
                api_key_value="sk-resp",
            )
            resp_cfg.pf_protocol = "openai_responses"
            resp_cfg.pf_fast_effort = "disabled"
            resp_cfg.reflect_reasoning_effort = "low"
            resp_llm = UnifiedDualModeLLM(resp_cfg, http_client=mock_http)
            # Even if `_dedup_enabled` was turned on, Responses/Anthropic MUST NOT rewrite images to `cache://`
            resp_llm._dedup_checked = True
            resp_llm._dedup_enabled = True
            resp_llm._uploaded_img_keys.add("0" * 24)
            sample_msgs = [
                {"role": "system", "content": "GUI agent"},
                {
                    "role": "user",
                    "content": [
                        {"type": "text", "text": "pick orb"},
                        {"type": "image_url", "image_url": {"url": "data:image/jpeg;base64,QUJD"}},
                    ],
                },
            ]
            out_chunks = [c async for c in resp_llm.stream_fast_action(sample_msgs)]
            assert "".join(out_chunks) == "right_click 640 520\n"
            assert seen_wire[-1][0] == "https://api.openai.com/v1/responses"
            assert seen_wire[-1][1]["reasoning"] == {"effort": "none"}
            assert seen_wire[-1][1]["input"][1]["content"][1]["type"] == "input_image"
            assert "cache_key" not in seen_wire[-1][1]["input"][1]["content"][1]
            assert resp_llm.last_usage.get("prompt_tokens") == 120

            ref_oa = await resp_llm.reflect_low_thinking(sample_msgs)
            assert "right_click orb" in ref_oa.content and ref_oa.reasoning_content == "plan loot orb"
            assert seen_wire[-1][1]["reasoning"] == {"effort": "low", "summary": "auto"}
            assert seen_wire[-1][1]["text"] == {"format": {"type": "json_object"}}
            assert ref_oa.usage.get("prompt_tokens") == 200

            # `verify_reflection` must boost thinking effort from `low` -> `max` (`xhigh` on wire)
            await resp_llm.verify_reflection(sample_msgs)
            assert seen_wire[-1][1]["reasoning"] == {"effort": "xhigh", "summary": "auto"}

            # Anthropic Messages slot (`claude-sonnet-5-6` adaptive forced thinking)
            anth_cfg = LLMConfig(
                dialect="anthropic_messages",
                base_url="https://my-claude-relay.example.com",
                model="claude-sonnet-5-6",
                api_key_value="sk-ant",
            )
            anth_cfg.pf_protocol = "anthropic_messages"
            anth_cfg.pf_fast_effort = "low"
            anth_cfg.reflect_reasoning_effort = "high"
            anth_llm = UnifiedDualModeLLM(anth_cfg, http_client=mock_http)
            anth_llm._dedup_checked = True
            anth_llm._dedup_enabled = True
            anth_chunks = [c async for c in anth_llm.stream_fast_action(sample_msgs)]
            assert "".join(anth_chunks) == "press f\n"
            assert seen_wire[-1][0] == "https://my-claude-relay.example.com/v1/messages"
            assert seen_wire[-1][1]["thinking"] == {"type": "adaptive"}
            assert seen_wire[-1][1]["output_config"] == {"effort": "low"}
            assert seen_wire[-1][1]["messages"][0]["content"][1]["type"] == "image"
            assert seen_wire[-1][2].get("x-api-key") == "sk-ant"
            # Anthropic streaming usage (`88 + 12 + 200 = 300` prompt tokens, `200` cached) feeds `SharedKVCacheMemory32K`
            assert anth_llm.last_usage.get("prompt_tokens") == 300
            assert anth_llm.last_usage.get("completion_tokens") == 7
            mem_chk = SharedKVCacheMemory32K(system_prompt="sys")
            mem_chk.record_usage(anth_llm.last_usage)
            assert mem_chk._last_reported_prompt_tokens == 300
            assert mem_chk._last_cached_tokens == 200

            ref_ant = await anth_llm.reflect_low_thinking(sample_msgs)
            assert '"task_completed":true' in ref_ant.content and ref_ant.reasoning_content == "claude adaptive reasoning"
            assert "raw JSON object only" in seen_wire[-1][1].get("system", "")

            # `detect_max_model_len` on bare Anthropic relay resolves `/v1/models` with `x-api-key`
            detected_len = await anth_llm.detect_max_model_len()
            assert detected_len == 200000
            assert seen_wire[-1][0] == "https://my-claude-relay.example.com/v1/models"
            assert seen_wire[-1][2].get("x-api-key") == "sk-ant"

            # Partial `playfast.fast_llm.protocol` hot-switch (`openai_responses` -> `deepseek`) must NOT be locked by old `cfg.dialect`
            from types import SimpleNamespace

            db_plug = DualBrainPlugin()
            sw_llm = UnifiedDualModeLLM(
                LLMConfig(dialect="openai_responses", base_url="https://api.openai.com/v1", model="gpt-5.4", api_key_value="sk-x"),
                http_client=mock_http,
            )
            sw_rt = SimpleNamespace(cfg=SimpleNamespace(agent=SimpleNamespace(device_target="windows", coord_space="norm")), llm=sw_llm, reflector=None)
            sw_bridge = SimpleNamespace(session=SimpleNamespace(runtime=sw_rt), app=None)
            db_plug.on_bridge_init(sw_bridge)
            db_plug.on_bridge_session_ready(sw_bridge, sw_bridge.session)
            assert sw_llm.cfg.pf_protocol == "openai_responses"
            db_plug.on_apply_config(sw_bridge, {"fast_llm": {"protocol": "deepseek"}})
            assert sw_llm.cfg.pf_protocol == "deepseek" and sw_llm.cfg.dialect == "deepseek"

            # Runtime HTTP 400 adaptive recovery on unknown renamed forced-thinking gateway model
            unk_cfg = LLMConfig(
                dialect="deepseek",
                base_url="https://relay.example.com/v1",
                model="enterprise-secret-model-v9",
                api_key_value="sk-rel",
            )
            unk_cfg.pf_fast_effort = "disabled"
            unk_llm = UnifiedDualModeLLM(unk_cfg, http_client=mock_http)
            before_n = len(seen_wire)
            unk_chunks = [c async for c in unk_llm.stream_fast_action([{"role": "user", "content": "roll"}])]
            assert "".join(unk_chunks) == "press d\n"
            assert len(seen_wire) - before_n == 2, "Should auto-recover on 1st 400 and succeed on retry!"
            assert seen_wire[-1][1]["reasoning_effort"] == "low" and seen_wire[-1][1]["max_tokens"] >= 1536
        finally:
            await mock_http.aclose()

    asyncio.run(_run_dual_brain_and_playbook_suite())

    # 19. Non-Live on-demand 1-step-1-image screen streaming alignment & Two-Stage Sliding Memory Compaction
    async def _run_streaming_and_memory_compaction_suite() -> None:
        import asyncio
        import tempfile
        import time
        import types
        from typing import Any, AsyncIterator
        from PIL import Image
        from plugins.memory_compaction import (
            DEFAULT_MAX_SUMMARY_CHARS,
            MemoryCompactionPlugin,
            compact_turn_snippet_high_snr,
        )
        from skydive_agent.api.server import create_app
        from skydive_agent.api.skydive_session import SkydiveAppSession
        from skydive_agent.config import AppConfig, ContextConfig
        from skydive_agent.context.memory import MemoryTurn, SharedKVCacheMemory32K
        from skydive_agent.llm.client import LLMCallResult
        from skydive_agent.types import ActionResult, ScreenFrame

        # 19a. Fix 1: `live_on=False` disables passive `media.frame.meta` background streaming for both
        #      ordinary tasks and persistent goal tasks while keeping baseline, `media.frame.request`, & ROI zoom intact.
        assert hb.DEFAULT_PLUGIN_MANAGER.get("memory_compaction") is not None
        assert isinstance(hb.DEFAULT_PLUGIN_MANAGER.get("memory_compaction"), MemoryCompactionPlugin)

        phys_w, phys_h = 1920, 1080
        capture_counter = [0]
        passive_capture_calls = [0]
        ws_pushed_json: list[dict[str, Any]] = []
        ui_out_events: list[dict[str, Any]] = []

        class _ChangingScreenOS(hb.HostOSBackend):
            device_target = "windows"

            def list_displays(self) -> list[dict[str, Any]]:
                return [{
                    "id": "1",
                    "index": 1,
                    "device": r"\\.\DISPLAY1",
                    "left": 0,
                    "top": 0,
                    "width": phys_w,
                    "height": phys_h,
                    "primary": True,
                    "active": True,
                }]

            def resolve_display(self, display_target: str = "auto") -> dict[str, Any]:
                return self.list_displays()[0]

            def _make_raw_img(self, w: int, h: int, bounds: tuple[int, int, int, int]) -> Any:
                capture_counter[0] += 1
                c = (20 + (capture_counter[0] * 37) % 200, 40, 70)
                rgb = Image.new("RGB", (w, h), c)

                class _Img:
                    def __init__(self) -> None:
                        self.rgb = rgb
                        self.display_bounds = bounds
                        self.display_id = "1"

                    def encode(self, *, jpeg_quality: int = 60, seq: int = 0) -> ScreenFrame:
                        import io as _io

                        buf = _io.BytesIO()
                        self.rgb.save(buf, format="JPEG", quality=jpeg_quality)
                        return ScreenFrame(
                            jpeg_bytes=buf.getvalue(),
                            width=self.rgb.width,
                            height=self.rgb.height,
                            seq=seq,
                            ts=time.time(),
                            display_bounds=self.display_bounds,
                            display_id=self.display_id,
                        )

                return _Img()

            def capture_screen(self, *, max_edge: int = 1280, display_target: str = "auto") -> Any:
                scale = min(1.0, float(max_edge) / float(max(phys_w, phys_h))) if max_edge > 0 else 1.0
                w = max(2, int(round(phys_w * scale)))
                h = max(2, int(round(phys_h * scale)))
                return self._make_raw_img(w, h, (0, 0, phys_w, phys_h))

            def capture_roi_image(
                self,
                *,
                display_target: str,
                roi_bounds: tuple[int, int, int, int],
                max_edge: int,
            ) -> tuple[Any, tuple[int, int, int, int]]:
                rx, ry, rw, rh = roi_bounds
                return self._make_raw_img(rw, rh, (rx, ry, rw, rh)), (0, 0, phys_w, phys_h)

            def crop_roi_image(
                self,
                raw_image: Any,
                roi_bounds: tuple[int, int, int, int],
                *,
                max_edge: int,
            ) -> tuple[Any, tuple[int, int, int, int]]:
                rx, ry, rw, rh = roi_bounds
                return self._make_raw_img(rw, rh, (rx, ry, rw, rh)), (0, 0, phys_w, phys_h)

            def create_executor(self, **kwargs: Any) -> Any:
                class _SimExec:
                    coord_space = "pixel"
                    display_target = "auto"

                    async def execute(self, cmd: Any, frame: Any = None) -> ActionResult:
                        await asyncio.sleep(0.08)
                        return ActionResult(command=cmd, ok=True, elapsed_ms=80.0, simulated=True)

                return _SimExec()

            def launch_detached(self, target: str) -> bool:
                return True

        class _OutWriter:
            def send(self, kind: int, payload: bytes) -> bool:
                if kind == hb.MSG_WS_JSON:
                    ui_out_events.append(json.loads(payload.decode("utf-8")))
                return True

            def send_json(self, kind: int, obj: Any) -> bool:
                if kind == hb.MSG_WS_JSON:
                    ui_out_events.append(obj)
                return True

        class _NoPassiveStreamLLM:
            def __init__(self) -> None:
                self.step = 0
                self.seen_prompts: list[str] = []
                self.seen_image_counts: list[int] = []
                self.seen_image_urls: list[str] = []
                self.last_usage: dict[str, int] = {"prompt_tokens": 180, "completion_tokens": 10}
                self.last_ttft_ms: float = 9.0

            def for_session(self, sid: str) -> "_NoPassiveStreamLLM":
                return self

            async def aclose(self) -> None:
                return None

            async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                self.step += 1
                last_content = messages[-1]["content"]
                if isinstance(last_content, list):
                    txt = "\n".join(p.get("text", "") for p in last_content if isinstance(p, dict) and p.get("type") == "text")
                    img_urls = [
                        str(p.get("image_url", {}).get("url", ""))
                        for p in last_content
                        if isinstance(p, dict) and p.get("type") == "image_url"
                    ]
                    imgs = len(img_urls)
                else:
                    txt = str(last_content)
                    img_urls = []
                    imgs = 0
                self.seen_prompts.append(txt)
                self.seen_image_counts.append(imgs)
                self.seen_image_urls.append(img_urls[-1] if img_urls else "")
                # Sleep across >1 screen_loop 0.24s interval while runtime.is_idle is False!
                await asyncio.sleep(0.26)
                if self.step == 1:
                    yield "zoom 400 200 900 520\n"
                elif self.step == 2:
                    yield "click 200 150\n"
                elif self.step == 3:
                    yield "wait 60\n"
                elif self.step == 4:
                    yield "zoom 500 300\n"
                elif self.step == 5:
                    yield "zoom_out\n"
                else:
                    yield 'done "finished on-demand test"\n'

            async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                return LLMCallResult(
                    content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                    reasoning_content="",
                    ttft_ms=6.0,
                    elapsed_ms=12.0,
                    usage={"prompt_tokens": 200, "completion_tokens": 16},
                )

        with tempfile.TemporaryDirectory() as td_stream:
            cfg_s = AppConfig()
            cfg_s.agent.device_target = "windows"
            cfg_s.agent.dry_run = False
            cfg_s.agent.coord_space = "pixel"
            cfg_s.agent.watch_max_edge = 1280
            cfg_s.agent.post_action_settle_ms = 0
            cfg_s.context.runs_dir = td_stream
            cfg_s.context.persistent_desktop_memory = False
            cfg_s.context.restore_recent_memory = False

            changing_os = _ChangingScreenOS()
            s_llm = _NoPassiveStreamLLM()
            s_bridge = hb.HostBridge(upstream, _OutWriter(), os_backend=changing_os)  # type: ignore[arg-type]
            s_bridge.adaptive_settle_enabled = False
            s_bridge.app = create_app(cfg_s)
            s_bridge.app.state.runtime.llm = s_llm
            s_bridge.app.state.runtime.reflector.llm = s_llm
            s_bridge.executor = changing_os.create_executor()
            s_bridge.ws = hb.BridgeWebSocket(s_bridge._on_server_text)

            orig_push_text = s_bridge.ws.push_text

            async def _spy_push_text(raw_t: str) -> None:
                try:
                    ws_pushed_json.append(json.loads(raw_t))
                except Exception:
                    pass
                await orig_push_text(raw_t)

            s_bridge.ws.push_text = _spy_push_text  # type: ignore[method-assign]

            orig_cap_changed = s_bridge.screen_capture.capture_if_changed

            def _spy_cap_changed(*a: Any, **kw: Any) -> Any:
                passive_capture_calls[0] += 1
                return orig_cap_changed(*a, **kw)

            s_bridge.screen_capture.capture_if_changed = _spy_cap_changed  # type: ignore[method-assign]

            s_bridge.session = SkydiveAppSession(s_bridge.ws, s_bridge.app.state.runtime)
            s_bridge.plugins.notify_session_ready(s_bridge, s_bridge.session)
            s_bridge.bind_session_local_executor(s_bridge.session)
            s_bridge.session.runtime.llm = s_llm
            s_bridge.session.runtime.reflector.llm = s_llm

            # Direct unit assertions on `_should_stream_screen`:
            s_bridge.live_on = False
            assert s_bridge._should_stream_screen() is False
            # Even when runtime is busy (`is_idle == False`) or persistent goal is running, `live_on=False` must NOT stream!
            s_bridge.session.runtime._state = "running"
            s_bridge.goal_text = "后台长程目标"
            s_bridge.goal_state = "running"
            assert s_bridge._should_stream_screen() is False, "Active non-Live task/goal should NOT passively stream!"
            s_bridge.goal_text = ""
            s_bridge.goal_state = ""
            s_bridge.session.runtime._state = "idle"
            s_bridge.live_on = True
            assert s_bridge._should_stream_screen() is True
            s_bridge.live_on = False

            sess_t = asyncio.create_task(s_bridge.session.run())
            screen_t = asyncio.create_task(s_bridge.screen_loop())
            try:
                await s_bridge.ws.push_text(json.dumps({
                    "type": "session.create",
                    "id": "stream_align_hello",
                    "ts": 0.0,
                    "data": {
                        "mode": "drive",
                        "modes": ["drive", "dry-run"],
                        "live": False,
                        "capabilities": ["fresh_frame", "virtual_cursor"],
                        "displays": [{"id": 1, "width_pt": phys_w, "height_pt": phys_h, "scale": 1.0, "origin": [0, 0]}],
                    },
                }))
                # Allow screen_loop to upload the single initial baseline frame (`latest_frame is None` -> 1 baseline).
                for _ in range(30):
                    if s_bridge.latest_frame is not None:
                        break
                    await asyncio.sleep(0.03)
                assert s_bridge.latest_frame is not None
                assert passive_capture_calls[0] == 0, f"Expected 0 passive capture_if_changed calls, got {passive_capture_calls[0]}"

                ws_pushed_json.clear()
                ui_out_events.clear()

                # Trigger non-Live multi-step task via pipe (`upload_fresh_baseline` + on-demand `media.frame.request`).
                await s_bridge.handle_pipe_message(
                    hb.MSG_WS_JSON,
                    json.dumps({"type": "input.text.append", "data": {"text": "局部放大点击并恢复全屏"}}).encode("utf-8"),
                )
                for _ in range(180):
                    if any(e.get("type") == "task.outcome" for e in ui_out_events):
                        break
                    await asyncio.sleep(0.03)

                assert s_llm.step == 6, f"Expected 6 steps (zoom -> click -> wait -> zoom -> zoom_out -> done), got {s_llm.step}"
                assert passive_capture_calls[0] == 0, (
                    f"Passive background screen_loop streamed {passive_capture_calls[0]} times while live_on=False!"
                )
                meta_events = [m for m in ws_pushed_json if m.get("type") == "media.frame.meta"]
                req_results = [m for m in ws_pushed_json if m.get("type") == "media.frame.result"]
                # Only the 1 explicit pre-task `upload_fresh_baseline()` should emit `media.frame.meta` (change_ratio=0.0)!
                assert len(meta_events) == 1 and meta_events[0]["data"].get("change_ratio") == 0.0, meta_events
                assert len(req_results) >= 5 and all(r["data"].get("ok") is True for r in req_results), req_results
                # Strictly 1 image per step (zero multi-frame `Motion sequence attached` bloat!)
                assert s_llm.seen_image_counts == [1, 1, 1, 1, 1, 1], f"Expected 1 image/step, got {s_llm.seen_image_counts}"
                assert all("Motion sequence attached" not in p for p in s_llm.seen_prompts)
                # Step 4 (right after `wait 60` on Step 3) MUST receive a fresh screenshot, never a frozen pre-wait image!
                assert s_llm.seen_image_urls[3] != "" and s_llm.seen_image_urls[3] != s_llm.seen_image_urls[2], (
                    "Post-wait step received frozen stale screenshot when live_on=False!"
                )
                assert "Zoomed 1:1 ROI active" in s_llm.seen_prompts[1], "Step 2 after zoom must receive ROI frame"
                assert "Zoomed 1:1 ROI active" not in s_llm.seen_prompts[2], "Step 3 after ROI click must restore full screen"
                assert "Zoomed 1:1 ROI active" in s_llm.seen_prompts[4], "Step 5 after 2nd zoom must receive ROI frame"
                assert "Zoomed 1:1 ROI active" not in s_llm.seen_prompts[5], "Step 6 after zoom_out must restore full screen"
            finally:
                s_bridge.stop_event.set()
                s_bridge.live_event.set()
                screen_t.cancel()
                await s_bridge.ws.close()
                await asyncio.gather(screen_t, sess_t, return_exceptions=True)

        # 19b. Fix 3: Two-Stage Sliding Memory Compaction (Stage 1 batch de-image + boilerplate strip keeping dry text
        #      & recent 12~15 screenshots; Stage 2 template-free high-SNR archive with 4800-char / ~1200-token budget).
        default_ctx_cfg = ContextConfig()
        assert default_ctx_cfg.max_summary_chars == DEFAULT_MAX_SUMMARY_CHARS == 4800, default_ctx_cfg.max_summary_chars
        custom_ctx_cfg = ContextConfig(max_summary_chars=2048)
        assert custom_ctx_cfg.max_summary_chars == 2048, "Explicit caller max_summary_chars override must be preserved"

        mem_cfg = ContextConfig(
            max_tokens=48000,
            reserve_output_tokens=2000,  # input_budget = 46,000 (high=41,400, idle=39,100, safe=29,900, target=23,000)
            evict_high_ratio=0.90,
            rollover_idle_ratio=0.85,
            evict_target_ratio=0.50,
            pin_prefix_tokens=2200,
            keep_initial_frame=True,
            image_token_estimate=900,
        )
        assert mem_cfg.max_summary_chars == 4800

        prev_mgr_bridge = hb.DEFAULT_PLUGIN_MANAGER.active_bridge
        hb.DEFAULT_PLUGIN_MANAGER.active_bridge = types.SimpleNamespace(
            desktop_perception_enabled=False,
            goal_text="",
            goal_state="",
            session=None,
        )
        try:
            mem = SharedKVCacheMemory32K("Shared immutable system prompt for GUI agent.", mem_cfg)

            def _mk_frame(seq_no: int) -> ScreenFrame:
                return ScreenFrame(
                    jpeg_bytes=b"\xff\xd8\xff\xdb" + (b"x" * 128),
                    width=1280,
                    height=720,
                    seq=seq_no,
                    ts=1700000000.0 + seq_no,
                    display_bounds=(0, 0, 1920, 1080),
                    display_id="1",
                )

            # Step 1 (pinned initial turn with screenshot seq=1)
            p1 = (
                "[MODE: FAST_ACTION]\n"
                "Timestamp: 10:00:01.000\n"
                "User request (text): 帮我打开 WeGame 启动云顶之弈并排位匹配\n"
                "Initial screenshot seq=1 captured at 10:00:01.000 (archived in D:\\runs\\history.txt).\n"
                "Screenshot resolution: 1280x720 pixels (X in 0..1280, Y in 0..720).\n"
                "Step: 1/160\n"
                "Emit exactly one GUI command, or stream the full sequence of screen overlay lines followed by done, "
                'or reply with `say "..."` + `done` (never output `noop` to a direct user request). No thinking or prose.'
            )
            assert mem.append_user(p1, frame=_mk_frame(1), pinned=True, ts=1700000001.0) is False
            mem.append_assistant('open_app "WeGame"', ts=1700000001.2)

            # Append Steps 2..20 (stays strictly below high_limit = 25,200 -> 100% pure append-only, zero mutation!)
            snapshot_step2_text = ""
            for s_idx in range(2, 21):
                if s_idx % 5 == 0:
                    u_txt = (
                        "[MODE: LOW_THINK_REFLECT]\n"
                        f"Timestamp: 10:00:{s_idx:02d}.000\n"
                        "Goal: 帮我打开 WeGame 启动云顶之弈并排位匹配\n"
                        f"Completed step: {s_idx}\n"
                        "Actions executed:\n"
                        f"- [10:00:{s_idx - 1:02d}.500] click {400 + s_idx} {300 + s_idx} -> error: uipi_blocked_{s_idx}\n"
                        f"Post-action screenshot seq={s_idx} (1280x720 px; use pixel coordinates X in 0..1280, Y in 0..720) "
                        "captured at 10:00:05.000 (saved in D:\\runs\\history.txt).\n"
                        "(Tools available via next_action_plan: `recall_history HH:MM:SS HH:MM:SS` | `run_bash <cmd>`.)\n"
                        f"WARNING: [3-Strike No-Effect Guard] step {s_idx} needs focus_window before clicking.\n"
                        "Critically verify from the screenshot whether the ENTIRE goal (including visual quality and completeness) "
                        "is truly achieved. Return strict JSON with exact keys: task_completed, should_continue, next_action_plan."
                    )
                    a_txt = json.dumps({
                        "task_completed": False,
                        "should_continue": True,
                        "next_action_plan": f"milestone_{s_idx}: focus_window WeGame then double_click launch button",
                    })
                else:
                    u_txt = (
                        "[MODE: FAST_ACTION]\n"
                        f"Timestamp: 10:00:{s_idx:02d}.000\n"
                        "Goal: 帮我打开 WeGame 启动云顶之弈并排位匹配\n"
                        "Screenshot resolution: 1280x720 pixels (X in 0..1280, Y in 0..720).\n"
                        f"Step: {s_idx}/160 (fast 2/12)\n"
                        f"Previous action: click {300 + s_idx} {200 + s_idx} -> OK (red crosshair marks exact landing point {300 + s_idx}, {200 + s_idx})\n"
                        f"[Action Feedback] Dry fact marker step_{s_idx}_feedback preserved.\n"
                        "Inspect the latest screenshot and stream updates. If complete, emit `done \"brief summary\"`. "
                        "Emit exactly one GUI command, or stream the full sequence of screen overlay lines followed by done."
                    )
                    a_txt = f"click {310 + s_idx} {210 + s_idx}"
                ev = mem.append_user(u_txt, frame=_mk_frame(s_idx), ts=1700000000.0 + s_idx)
                assert ev is False, f"Unexpected mutation below watermark at step {s_idx}!"
                if s_idx == 2:
                    snapshot_step2_text = mem._turns[-1].text
                mem.append_assistant(a_txt, ts=1700000000.2 + s_idx)

            st_before = mem.stats()
            assert st_before["prefix_epoch"] == 0 and st_before["needs_prefill"] is False
            assert st_before["evicted_turns"] == 0 and st_before["attached_images"] == 20
            assert mem._turns[2].text == snapshot_step2_text, "Historical message mutated below watermark!"

            # Continue appending Steps 21..28 until `evict_high_ratio` (25,200 tokens) triggers Stage 1!
            triggered_stage1 = False
            for s_idx in range(21, 30):
                u_txt = (
                    "[MODE: FAST_ACTION]\n"
                    f"Timestamp: 10:00:{s_idx:02d}.000\n"
                    "Goal: 帮我打开 WeGame 启动云顶之弈并排位匹配\n"
                    "Screenshot resolution: 1280x720 pixels (X in 0..1280, Y in 0..720).\n"
                    f"Step: {s_idx}/160\n"
                    f"Previous action: click {300 + s_idx} {200 + s_idx} -> OK\n"
                    "Inspect the latest screenshot and stream updates. If complete, emit `done \"brief summary\"`."
                )
                ev = mem.append_user(u_txt, frame=_mk_frame(s_idx), ts=1700000000.0 + s_idx)
                mem.append_assistant(f"click {310 + s_idx} {210 + s_idx}", ts=1700000000.2 + s_idx)
                if ev:
                    triggered_stage1 = True
                    break

            assert triggered_stage1, "Expected watermark crossing to trigger Stage 1 image pruning!"
            st_stage1 = mem.stats()
            # Stage 1 MUST NOT delete any historical text turns!
            assert st_stage1["evicted_turns"] == 0 and st_stage1["eviction_events"] == 0, st_stage1
            assert st_stage1["has_compaction_summary"] is False
            assert st_stage1["prefix_epoch"] == 1 and st_stage1["needs_prefill"] is True
            assert st_stage1["estimated_tokens"] <= int(0.65 * mem.input_budget), (
                f"Stage 1 did not drop tokens below 0.65 * input_budget: {st_stage1}"
            )
            # Pinned initial frame (seq=1) + recent 14 steps' live screenshots remain attached (1 + 14 = 15)
            assert mem._turns[0].pinned and mem._turns[0].frame is not None and mem._turns[0].frame.seq == 1
            unpinned_live_imgs = sum(len(t.all_frames()) for t in mem._turns[2:])
            assert 12 <= unpinned_live_imgs <= 15, f"Expected 12..15 recent live images kept, got {unpinned_live_imgs}"

            # Verify older de-imaged turns (e.g. Step 2 fast turn at idx=2, Step 5 reflect turn at idx=8):
            step2_turn = mem._turns[2]
            assert step2_turn.frame is None and step2_turn.extra_frames == []
            assert "[archived img seq=2 in history.txt]" in step2_turn.text
            assert "[MODE: FAST_ACTION]" not in step2_turn.text
            assert "Screenshot resolution:" not in step2_turn.text
            assert "Inspect the latest screenshot" not in step2_turn.text
            assert "Previous action: click 302 202 -> OK" in step2_turn.text
            assert "step_2_feedback preserved" in step2_turn.text

            step5_user = mem._turns[8]
            step5_asst = mem._turns[9]
            assert step5_user.frame is None
            assert "[archived img seq=5 in history.txt]" in step5_user.text
            assert "[MODE: LOW_THINK_REFLECT]" not in step5_user.text
            assert "Critically verify from the screenshot" not in step5_user.text
            assert "uipi_blocked_5" in step5_user.text
            assert "3-Strike No-Effect Guard" in step5_user.text
            assert "milestone_5: focus_window WeGame" in step5_asst.text

            # Recent turns (e.g. newest user turn) MUST keep both live screenshot and original verbatim text untouched!
            newest_user = mem._turns[-2]
            assert newest_user.frame is not None
            assert "[MODE: FAST_ACTION]" in newest_user.text and "Screenshot resolution:" in newest_user.text

            # Stage 2: Simulate hundreds of dense text turns exceeding `safe_limit` / `target_limit` so oldest
            # `(user, assistant)` pairs evict into the 4800-char (~1,200-token) high-SNR archive summary!
            long_goal_header = "持续推进排位赛并在对局加载与选秀阶段保持策略连贯不丢失前置装备合成路线" * 3
            for extra_step in range(30, 265):
                dense_user = (
                    "[MODE: FAST_ACTION]\n"
                    f"Timestamp: 10:{(extra_step // 60) % 60:02d}:{extra_step % 60:02d}.000\n"
                    f"Goal: {long_goal_header}\n"
                    "Screenshot resolution: 1280x720 pixels (X in 0..1280, Y in 0..720).\n"
                    f"Step: {extra_step}/300\n"
                    f"Previous action: drag 420 680 610 520 -> ERR(slot_locked_{extra_step})\n"
                    f"[Action Feedback] Bench slot {extra_step} locked during carousel transition.\n"
                    "Inspect the latest screenshot and stream updates. If complete, emit `done \"brief summary\"`. "
                    "Emit exactly one GUI command, or stream the full sequence of screen overlay lines followed by done."
                )
                mem.append_user(dense_user, frame=None, ts=1700001000.0 + extra_step)
                if extra_step % 2 == 0:
                    mem.append_assistant(
                        json.dumps({
                            "task_completed": False,
                            "should_continue": True,
                            "next_action_plan": f"plan_{extra_step}: wait for carousel round to finish then equip item_{extra_step}",
                        }, ensure_ascii=False),
                        ts=1700001000.2 + extra_step,
                    )
                else:
                    mem.append_assistant(f"click {500 + (extra_step % 100)} 620", ts=1700001000.2 + extra_step)

            st_stage2 = mem.stats()
            assert st_stage2["evicted_turns"] > 0 and st_stage2["has_compaction_summary"] is True, st_stage2
            summary_turn = next(t for t in mem._turns if t.tag == "compaction_summary_user")
            summary_body = summary_turn.text

            # Verify zero boilerplate waste in Stage 2 summary & preservation of archived seq + outcomes + slow conclusions!
            assert "[MODE: FAST_ACTION]" not in summary_body
            assert "[MODE: LOW_THINK_REFLECT]" not in summary_body
            assert "Screenshot resolution:" not in summary_body
            assert "Inspect the latest screenshot" not in summary_body
            assert '{"task_completed"' not in summary_body, f"Raw JSON keys leaked into summary: {summary_body[:400]}"
            assert "[Slow Reflect: continue]" in summary_body
            assert "slot_locked_" in summary_body, "Long Goal header crowded out actual action failure outcome!"
            # Verify Stage 2 summary capacity expanded beyond old 3200-char limit up toward 4800 chars (~1,200 tokens)!
            summary_lines_only = "\n".join(summary_body.splitlines()[1:])
            assert 3400 < len(summary_lines_only) <= 4800, (
                f"Expected summary lines to utilize expanded 4800-char budget (>3400, <=4800), got {len(summary_lines_only)}"
            )

            # Also verify `compact_turn_snippet_high_snr` preserves `[img seq=...]` from Stage-1 de-imaged turns!
            deimaged_snip = compact_turn_snippet_high_snr(step2_turn)
            assert "[img seq=2]" in deimaged_snip, f"Lost archived image seq in Stage 2 snippet: {deimaged_snip}"
            assert "click 302 202 -> OK" in deimaged_snip

            # Verify `prune_old_images` (called by upstream `runtime.py` on WAN endpoints after >6 images)
            # stays 100% no-op below the sliding-window watermark (preserving Prefix KV-Cache!), while `force=True` still prunes.
            wan_mem = SharedKVCacheMemory32K("Shared immutable system prompt.", mem_cfg)
            for w_step in range(1, 10):
                assert wan_mem.append_user(
                    f"[MODE: FAST_ACTION]\nGoal: 云端缓存测试\nStep: {w_step}/36\nInspect the latest screenshot.",
                    frame=_mk_frame(w_step),
                    pinned=(w_step == 1),
                ) is False
                wan_mem.append_assistant(f"click {100 + w_step} 200")
            assert wan_mem.prune_old_images(keep_recent_frames=3) == 0
            assert wan_mem.stats()["prefix_epoch"] == 0 and wan_mem.stats()["attached_images"] == 9

            # Verify `[BASH TOOL RESULT]` stdout containing `Post-action screenshot seq=99` never fabricates `[archived img seq=99]`
            from plugins.memory_compaction import strip_deimaged_user_boilerplate

            bash_turn_txt = (
                "[MODE: LOW_THINK_REFLECT]\n"
                "Goal: 检查日志\n"
                "[BASH TOOL RESULT]\n"
                "exit_code=0\n"
                "stdout:\n"
                "Post-action screenshot seq=99 (1280x720 px)\n"
                "Return strict JSON with exact keys: task_completed, should_continue, next_action_plan."
            )
            cleaned_bash = strip_deimaged_user_boilerplate(bash_turn_txt, archived_seqs=None)
            assert "[archived img seq=" not in cleaned_bash, cleaned_bash
            assert "Post-action screenshot seq=99" in cleaned_bash
            bash_snip = compact_turn_snippet_high_snr(MemoryTurn(role="user", text=bash_turn_txt, frame=None))
            assert "[img seq=" not in bash_snip, bash_snip

            # Verify `rollover_for_prefill` (`>= rollover_idle_ratio` = 0.85, `< evict_high_ratio` = 0.90)
            # also executes Stage 1 image pruning + boilerplate stripping first without deleting text turns!
            idle_mem = SharedKVCacheMemory32K("Shared immutable system prompt.", mem_cfg)
            for r_step in range(1, 26):
                idle_u = (
                    "[MODE: FAST_ACTION]\n"
                    f"Timestamp: 11:00:{r_step:02d}.000\n"
                    "Goal: 测试空闲水位线滑窗\n"
                    "Screenshot resolution: 1280x720 pixels (X in 0..1280, Y in 0..720).\n"
                    f"Step: {r_step}/160\n"
                    f"Previous action: click {100 + r_step} 200 -> OK\n"
                    "Inspect the latest screenshot and stream updates."
                )
                assert idle_mem.append_user(idle_u, frame=_mk_frame(r_step), pinned=(r_step == 1)) is False
                idle_mem.append_assistant(f"click {100 + r_step} 200")
                if idle_mem.should_idle_rollover():
                    break
            assert idle_mem.should_idle_rollover() is True
            assert idle_mem.rollover_for_prefill() is True
            idle_st = idle_mem.stats()
            assert idle_st["evicted_turns"] == 0 and idle_st["needs_prefill"] is True, idle_st
            assert idle_st["estimated_tokens"] <= int(0.65 * idle_mem.input_budget), idle_st

            # Verify Stage 2 unjams orphaned leading assistant turns and accounts for summary token reserve!
            small_cfg = ContextConfig(
                max_tokens=9000,
                reserve_output_tokens=1000,  # input_budget = 8,000
                evict_high_ratio=0.90,
                rollover_idle_ratio=0.85,
                evict_target_ratio=0.55,
                pin_prefix_tokens=0,
                keep_initial_frame=False,
            )
            unjam_mem = SharedKVCacheMemory32K("System prompt.", small_cfg)
            unjam_mem._turns.append(MemoryTurn(role="assistant", text="orphaned assistant turn"))
            saw_unjam_evict = False
            for u_i in range(1, 70):
                did_ev = unjam_mem.append_user(
                    f"User step {u_i}: " + ("执行复杂表格录入与校验结果记录 " * 6),
                    frame=None,
                )
                if did_ev:
                    saw_unjam_evict = True
                    post_ev_tok = unjam_mem.stats()["estimated_tokens"]
                    assert post_ev_tok <= int(0.65 * unjam_mem.input_budget), (
                        f"Post-compaction tokens exceeded safe limit despite summary reserve: {post_ev_tok}"
                    )
                unjam_mem.append_assistant(f"click {100 + u_i} 240")
            assert saw_unjam_evict is True
            unjam_st = unjam_mem.stats()
            assert unjam_st["evicted_turns"] > 0 and unjam_st["has_compaction_summary"] is True
            assert unjam_st["estimated_tokens"] <= int(0.90 * unjam_mem.input_budget), unjam_st
            roles_seq = [m["role"] for m in unjam_mem.messages()]
            assert roles_seq[0] == "system"
            assert all(roles_seq[i] != roles_seq[i - 1] for i in range(2, len(roles_seq))), roles_seq
        finally:
            hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_mgr_bridge

    asyncio.run(_run_streaming_and_memory_compaction_suite())

    # 20. Regression suite for Issues 3, 4, and 5:
    #     - Fix C: Double fullwidth pipe `<｜｜DSML｜｜>` multi-line blocks across all 4 plugins
    #              + malformed/unclosed-quote DSML silent recovery (streaming & single-line)
    #     - Fix B: ActionGuard `cycle_len=1` progress-aware loop_note rewrite vs zero-effect / 2-step loop
    #     - Fix B: Win32 `_PlayfastWindowsExecutor` humanized key press/rebound & same-coord click rebound
    from plugins.runtime_guards import normalize_malformed_dsml_line

    # 20a. `<｜｜DSML｜｜>` multi-line blocks across win_desktop, roi_zoom, goal_supervisor, desktop_shortcuts
    def _feed_chunked(raw_text: str, chunk_size: int = 5) -> list[Any]:
        p = LineActionParser()
        cmds: list[Any] = []
        for idx in range(0, len(raw_text), chunk_size):
            cmds.extend(p.feed(raw_text[idx : idx + chunk_size]))
        cmds.extend(p.flush())
        return cmds

    fw_drag = _feed_chunked(
        "<｜｜DSML｜｜ calls>\n"
        '<｜｜DSML｜｜ invoke name="drag">\n'
        '<｜｜DSML｜｜ parameter name="x">400</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="y">385</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="x2">700</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="y2">520</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="button">right</｜｜DSML｜｜ parameter>\n'
        "</｜｜DSML｜｜ invoke>\n"
        "</｜｜DSML｜｜ calls>\n"
    )
    assert len(fw_drag) == 1 and fw_drag[0].verb == "drag", fw_drag
    assert fw_drag[0].args == {"x1": 400, "y1": 385, "x2": 700, "y2": 520, "button": "right"}, fw_drag[0].args

    fw_click = _feed_chunked(
        "<｜｜DSML｜｜ calls>\n"
        '<｜｜DSML｜｜ invoke name="click">\n'
        '<｜｜DSML｜｜ parameter name="x">512</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="y">288</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="button">middle</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="ms">180</｜｜DSML｜｜ parameter>\n'
        "</｜｜DSML｜｜ invoke>\n"
        "</｜｜DSML｜｜ calls>\n"
    )
    assert len(fw_click) == 1 and fw_click[0].verb == "click", fw_click
    assert fw_click[0].args == {"x": 512, "y": 288, "button": "middle", "ms": 180}, fw_click[0].args

    fw_zoom = _feed_chunked(
        "<｜｜DSML｜｜ calls>\n"
        '<｜｜DSML｜｜ invoke name="zoom">\n'
        '<｜｜DSML｜｜ parameter name="x1">0</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="y1">520</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="x2">1280</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="y2">720</｜｜DSML｜｜ parameter>\n'
        "</｜｜DSML｜｜ invoke>\n"
        "</｜｜DSML｜｜ calls>\n"
    )
    assert len(fw_zoom) == 1 and fw_zoom[0].verb == "zoom", fw_zoom
    assert fw_zoom[0].args == {"x1": 0, "y1": 520, "x2": 1280, "y2": 720}, fw_zoom[0].args

    fw_goal = _feed_chunked(
        "<｜｜DSML｜｜ calls>\n"
        '<｜｜DSML｜｜ invoke name="goal_set">\n'
        '<｜｜DSML｜｜ parameter name="text">盯紧下载完成</｜｜DSML｜｜ parameter>\n'
        "</｜｜DSML｜｜ invoke>\n"
        "</｜｜DSML｜｜ calls>\n"
    )
    assert len(fw_goal) == 1 and fw_goal[0].verb == "goal_set", fw_goal
    assert fw_goal[0].args == {"text": "盯紧下载完成"}, fw_goal[0].args

    fw_shortcuts = _feed_chunked(
        "<｜｜DSML｜｜ calls>\n"
        '<｜｜DSML｜｜ invoke name="focus_window">\n'
        '<｜｜DSML｜｜ parameter name="query">WeGame</｜｜DSML｜｜ parameter>\n'
        "</｜｜DSML｜｜ invoke>\n"
        '<｜｜DSML｜｜ invoke name="paste">\n'
        '<｜｜DSML｜｜ parameter name="text">你好 DSML</｜｜DSML｜｜ parameter>\n'
        "</｜｜DSML｜｜ invoke>\n"
        "</｜｜DSML｜｜ calls>\n"
    )
    assert len(fw_shortcuts) == 2, fw_shortcuts
    assert fw_shortcuts[0].verb == "focus_window" and fw_shortcuts[0].args == {"query": "WeGame"}, fw_shortcuts[0]
    assert fw_shortcuts[1].verb == "paste" and fw_shortcuts[1].args == {"text": "你好 DSML"}, fw_shortcuts[1]

    # 20b. Malformed DSML recovery (real failure samples, streaming & single-line, quote balance & idempotency)
    bad_zoom_sample = '<｜｜DSML｜｜ invoke name="zoom 0 520 1280 720</｜｜DSML｜｜ parameter>'
    z_direct = parse_action_line(bad_zoom_sample)
    assert z_direct is not None and z_direct.verb == "zoom", z_direct
    assert z_direct.args == {"x1": 0, "y1": 520, "x2": 1280, "y2": 720}, z_direct.args

    z_stream = _feed_chunked(f"<｜｜DSML｜｜ calls>\n{bad_zoom_sample}\n</｜｜DSML｜｜ calls>\n", chunk_size=5)
    assert len(z_stream) == 1 and z_stream[0].verb == "zoom", z_stream
    assert z_stream[0].args == {"x1": 0, "y1": 520, "x2": 1280, "y2": 720}, z_stream[0].args

    z_single_wrapped = parse_action_line(f"<｜｜DSML｜｜ calls>{bad_zoom_sample}</｜｜DSML｜｜ calls>")
    assert z_single_wrapped is not None and z_single_wrapped.verb == "zoom", z_single_wrapped
    assert z_single_wrapped.args == {"x1": 0, "y1": 520, "x2": 1280, "y2": 720}, z_single_wrapped.args

    z_trailing_q = parse_action_line('<｜｜DSML｜｜ invoke name="zoom 0 520 1280 720">')
    assert z_trailing_q is not None and z_trailing_q.verb == "zoom", z_trailing_q
    assert z_trailing_q.args == {"x1": 0, "y1": 520, "x2": 1280, "y2": 720}, z_trailing_q.args

    c_missing_q = parse_action_line('<｜DSML｜ invoke name="click 520 340>')
    assert c_missing_q is not None and c_missing_q.verb == "click", c_missing_q
    assert c_missing_q.args == {"x": 520, "y": 340}, c_missing_q.args

    p_unquoted = parse_action_line("<｜｜DSML｜｜ invoke name=press f>")
    assert p_unquoted is not None and p_unquoted.verb == "press" and p_unquoted.args == {"keys": ["f"]}, p_unquoted

    z_hdr_repaired = _feed_chunked(
        '<｜｜DSML｜｜ invoke name="zoom>\n'
        '<｜｜DSML｜｜ parameter name="x1">10</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="y1">20</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="x2">310</｜｜DSML｜｜ parameter>\n'
        '<｜｜DSML｜｜ parameter name="y2">220</｜｜DSML｜｜ parameter>\n'
        "</｜｜DSML｜｜ invoke>\n"
    )
    assert len(z_hdr_repaired) == 1 and z_hdr_repaired[0].verb == "zoom", z_hdr_repaired
    assert z_hdr_repaired[0].args == {"x1": 10, "y1": 20, "x2": 310, "y2": 220}, z_hdr_repaired[0].args

    paste_balanced = parse_action_line('<｜｜DSML｜｜ invoke name="paste "你好世界">')
    assert paste_balanced is not None and paste_balanced.verb == "paste" and paste_balanced.args == {"text": "你好世界"}, paste_balanced
    paste_trailing_q = parse_action_line('<｜｜DSML｜｜ invoke name="paste "你好世界"">')
    assert paste_trailing_q is not None and paste_trailing_q.verb == "paste" and paste_trailing_q.args == {"text": "你好世界"}, paste_trailing_q
    say_quoted = parse_action_line('<｜｜DSML｜｜ invoke name="say" "hello">')
    assert say_quoted is not None and say_quoted.verb == "say" and say_quoted.args == {"text": "hello"}, say_quoted

    for sample in (
        bad_zoom_sample,
        '<｜｜DSML｜｜ invoke name="zoom">',
        '<｜｜DSML｜｜ invoke name="zoom>',
        '<｜｜DSML｜｜ invoke name="paste "你好世界"">',
    ):
        once = normalize_malformed_dsml_line(sample)
        twice = normalize_malformed_dsml_line(once)
        assert once == twice, f"normalize_malformed_dsml_line is not idempotent: {once!r} != {twice!r}"

    # 20c. ActionGuard `cycle_len=1` progress rewrite vs zero-effect vs `2-step` loop
    async def _run_loop_note_and_cadence_suite() -> None:
        from skydive_agent.types import ScreenFrame

        class _LoopOSStub:
            def __init__(self) -> None:
                self.snap = DesktopStateSnapshot(window_title="Game", focus_id=1, cursor_busy=False)
                self.data_dir: Path = Path(".")

            def query_desktop_state(self) -> DesktopStateSnapshot:
                return self.snap

            def is_cursor_busy(self) -> bool:
                return False

            def has_held_inputs(self, executor: Any) -> bool:
                return False

            def release_held_inputs(self, executor: Any) -> int:
                return 0

            def get_playfast_data_dir(self) -> Path:
                return self.data_dir

        loop_os = _LoopOSStub()
        prev_ab = hb.DEFAULT_PLUGIN_MANAGER.active_bridge
        hb.DEFAULT_PLUGIN_MANAGER.active_bridge = type(
            "_LoopBridge",
            (),
            {
                "os_backend": loop_os,
                "no_effect_max_streak": 3,
                "adaptive_settle_enabled": False,
                "desktop_perception_enabled": False,
                "playbook_enabled": False,
                "goal_text": "",
                "goal_state": "",
                "executor": object(),
                "session": None,
            },
        )()
        try:
            with tempfile.TemporaryDirectory(prefix="pf_loop_note_") as ln_dir:
                loop_os.data_dir = Path(ln_dir)
                cfg_ln = AppConfig()
                cfg_ln.agent.dry_run = False
                cfg_ln.agent.auto_capture_screen = False
                cfg_ln.agent.fast_burst_max_steps = 10
                cfg_ln.agent.post_action_settle_ms = 0
                cfg_ln.agent.coord_space = "pixel"
                cfg_ln.context.runs_dir = ln_dir
                cfg_ln.context.persistent_desktop_memory = False
                cfg_ln.context.restore_recent_memory = False

                colors = [
                    (24, 28, 36),
                    (220, 60, 60),
                    (60, 210, 120),
                    (70, 110, 240),
                    (235, 195, 45),
                ]
                cur_fr = [_make_jpeg_frame(colors[0], 1)]
                on_exec_fn: list[Any] = []

                class _LoopExec:
                    async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> ActionResult:
                        if on_exec_fn:
                            on_exec_fn[0](cmd)
                        return ActionResult(command=cmd, ok=True, elapsed_ms=1.0)

                def _prov(next_seq: int) -> ScreenFrame:
                    fr = cur_fr[0]
                    return ScreenFrame(
                        jpeg_bytes=fr.jpeg_bytes,
                        width=fr.width,
                        height=fr.height,
                        seq=next_seq,
                        ts=time.time() + 0.001,
                        display_bounds=fr.display_bounds,
                        display_id="1",
                    )

                rt_ln = SkyDiveRuntime(
                    cfg_ln,
                    executor=_LoopExec(),
                    frame_provider=_prov,
                    fresh_frame_provider=_prov,
                )
                rt_ln._store_captured_frame(cur_fr[0], "init")

                async def _run_case(actions: list[str], mutate_fn: Any, goal_txt: str) -> list[str]:
                    reflect_prompts: list[str] = []
                    on_exec_fn[:] = [mutate_fn]
                    cur_fr[0] = _make_jpeg_frame(colors[0], 1)
                    rt_ln._store_captured_frame(cur_fr[0], "reset")

                    class _SeqLLM:
                        def __init__(self) -> None:
                            self.i = 0
                            self.last_usage = {"prompt_tokens": 50, "completion_tokens": 6}
                            self.last_ttft_ms = 2.0

                        async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                            if self.i < len(actions):
                                act = actions[self.i]
                                self.i += 1
                                yield f"{act}\n"
                            else:
                                yield 'done "ok"\n'

                        async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                            reflect_prompts.append(str(messages[-1].get("content")))
                            return LLMCallResult(
                                content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}',
                                reasoning_content="",
                                ttft_ms=2.0,
                                elapsed_ms=4.0,
                                usage={},
                            )

                        async def aclose(self) -> None:
                            return None

                    llm_s = _SeqLLM()
                    rt_ln.llm = llm_s
                    rt_ln.reflector.llm = llm_s
                    await rt_ln.submit_text(goal_txt, wait=True)
                    return reflect_prompts

                # Case 1: cycle_len=1 with real screen progress (no_effect_streak == 0)
                idx1 = [0]

                def _advance_screen(_cmd: ActionCommand) -> None:
                    idx1[0] += 1
                    cur_fr[0] = _make_jpeg_frame(colors[idx1[0] % len(colors)], idx1[0] + 1)

                rp_progress = await _run_case(["press f", "press f"], _advance_screen, "连续按 f 推进进度")
                assert rp_progress, "Expected reflection on cycle_len=1"
                assert "repeated `press f` across consecutive steps" in rp_progress[0], rp_progress[0]
                assert "screen pixels/OS state changed after the latest step" in rp_progress[0], rp_progress[0]
                assert "Abandon this failing sequence" not in rp_progress[0], rp_progress[0]

                # Case 2: cycle_len=1 with zero screen/OS change (no_effect_streak > 0)
                rp_stuck = await _run_case(["press f", "press f"], lambda _c: None, "按 f 无变化")
                assert rp_stuck, "Expected reflection on zero-effect cycle_len=1"
                assert "Abandon this failing sequence" in rp_stuck[0], rp_stuck[0]

                # Case 3: cycle_len=2 oscillation even when every step changes the screen
                idx3 = [0]

                def _advance_screen_2(_cmd: ActionCommand) -> None:
                    idx3[0] += 1
                    cur_fr[0] = _make_jpeg_frame(colors[idx3[0] % len(colors)], idx3[0] + 1)

                rp_osc = await _run_case(
                    ["click 80 60", "click 220 120", "click 80 60", "click 220 120"],
                    _advance_screen_2,
                    "来回切换点击",
                )
                assert rp_osc, "Expected reflection on cycle_len=2"
                assert "entered a 2-step repeating loop" in rp_osc[0], rp_osc[0]
                assert "Abandon this failing sequence" in rp_osc[0], rp_osc[0]
        finally:
            hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_ab

        # 20d. Win32 `_PlayfastWindowsExecutor` humanized key press/rebound & same-coord click rebound
        if sys.platform == "win32":
            import os_backend.windows as win_os_c
            import skydive_agent.actions.windows_executor as win_exec_c
            from plugins.win_desktop import create_playfast_windows_executor as make_pf_win_ex

            ev_log: list[tuple[float, int, int, int]] = []  # (ts, type, flags, vk_or_0)

            class _TimedInputProxy:
                def send_inputs(self, batch: list[Any]) -> None:
                    ts = time.perf_counter()
                    for it in batch:
                        itype = int(it.type)
                        if itype == 1:
                            ev_log.append((ts, 1, int(it.u.ki.dwFlags), int(it.u.ki.wVk)))
                        else:
                            ev_log.append((ts, 0, int(it.u.mi.dwFlags), 0))

            orig_rc = win_os_c.read_os_cursor_pos
            orig_ld = win_exec_c.list_windows_displays
            win_os_c.read_os_cursor_pos = lambda: (900, 500)
            win_exec_c.list_windows_displays = lambda: [
                {"id": 1, "device": r"\\.\DISPLAY1", "left": 0, "top": 0, "width": 2560, "height": 1080, "primary": True}
            ]
            try:
                cadence_ex = make_pf_win_ex(input_proxy=_TimedInputProxy(), display_target="1")
                fr_c = ScreenFrame(
                    jpeg_bytes=b"x",
                    width=2560,
                    height=1080,
                    seq=1,
                    display_bounds=(0, 0, 2560, 1080),
                    display_id="1",
                )

                # Consecutive single-key `press f`
                press_f_cmd = parse_action_line("press f")
                assert press_f_cmd is not None
                assert (await cadence_ex.execute(press_f_cmd, fr_c)).ok
                assert (await cadence_ex.execute(press_f_cmd, fr_c)).ok
                key_evs = [e for e in ev_log if e[1] == 1]
                assert len(key_evs) == 4, f"Expected 4 key events for two `press f`, got {key_evs}"
                hold1_ms = (key_evs[1][0] - key_evs[0][0]) * 1000.0
                gap_ms = (key_evs[2][0] - key_evs[1][0]) * 1000.0
                hold2_ms = (key_evs[3][0] - key_evs[2][0]) * 1000.0
                assert hold1_ms >= 28.0, f"First `press f` hold too short: {hold1_ms:.1f}ms"
                assert hold2_ms >= 28.0, f"Second `press f` hold too short: {hold2_ms:.1f}ms"
                assert gap_ms >= 38.0, f"Rebound gap between `press f` presses too short: {gap_ms:.1f}ms"

                # Combo `hotkey ctrl+s`
                ev_log.clear()
                hk_cmd = parse_action_line("hotkey ctrl+s")
                assert hk_cmd is not None
                assert (await cadence_ex.execute(hk_cmd, fr_c)).ok
                hk_evs = [e for e in ev_log if e[1] == 1]
                assert len(hk_evs) == 4, f"Expected 4 key events for `hotkey ctrl+s`, got {hk_evs}"
                down_gap_ms = (hk_evs[1][0] - hk_evs[0][0]) * 1000.0
                combo_hold_ms = (hk_evs[2][0] - hk_evs[1][0]) * 1000.0
                up_gap_ms = (hk_evs[3][0] - hk_evs[2][0]) * 1000.0
                assert down_gap_ms >= 8.0, f"Combo key-down stagger too short: {down_gap_ms:.1f}ms"
                assert combo_hold_ms >= 25.0, f"Combo hold too short: {combo_hold_ms:.1f}ms"
                assert up_gap_ms >= 4.0, f"Combo key-up stagger too short: {up_gap_ms:.1f}ms"

                # Consecutive same-coordinate `click 900 500`
                ev_log.clear()
                clk_cmd = parse_action_line("click 900 500")
                assert clk_cmd is not None
                assert (await cadence_ex.execute(clk_cmd, fr_c)).ok
                assert (await cadence_ex.execute(clk_cmd, fr_c)).ok
                click_ups = [e[0] for e in ev_log if e[1] == 0 and (e[2] & 0x0004) != 0]
                click_downs = [e[0] for e in ev_log if e[1] == 0 and (e[2] & 0x0002) != 0]
                assert len(click_downs) == 2 and len(click_ups) == 2, f"Unexpected click events: {ev_log}"
                rebound_ms = (click_downs[1] - click_ups[0]) * 1000.0
                assert rebound_ms >= 72.0, f"Same-coord consecutive click rebound too short: {rebound_ms:.1f}ms"
            finally:
                win_os_c.read_os_cursor_pos = orig_rc
                win_exec_c.list_windows_displays = orig_ld

    asyncio.run(_run_loop_note_and_cadence_suite())

    # 21. Pagoda FoldBlock Compaction (Tier-1 -> Tier-2) + Slow-Brain Async Bypass KEEP/DROP Distillation
    #     + Stage-1 `recall_history seq A-B` direct pointers + 100% lossless fallback.
    async def _run_pagoda_fold_and_slow_distill_suite() -> None:
        from typing import Any, AsyncIterator
        import httpx
        import types
        from plugins.dual_brain import DualBrainRouterLLM
        from plugins.memory_compaction import (
            DEFAULT_MAX_SUMMARY_CHARS,
            FoldBlock,
            compact_turn_snippet_high_snr,
            strip_deimaged_user_boilerplate,
        )
        from skydive_agent.agent.reflector import PostActionReflector
        from skydive_agent.config import ContextConfig, LLMConfig
        from skydive_agent.context.history_store import parse_recall_directive
        from skydive_agent.context.memory import MemoryTurn, SharedKVCacheMemory32K
        from skydive_agent.llm.client import LLMCallResult, UnifiedDualModeLLM
        from skydive_agent.types import ScreenFrame

        def _mk_fr(seq_no: int) -> ScreenFrame:
            return ScreenFrame(
                jpeg_bytes=b"\xff\xd8\xff\xdb" + (b"z" * 128),
                width=1280,
                height=720,
                seq=seq_no,
                ts=1700000000.0 + seq_no,
                display_bounds=(0, 0, 1920, 1080),
                display_id="1",
            )

        # 21a. Stage-1 direct `recall_history seq A-B` pointer & backward compatibility with Section 19 assertions.
        single_cleaned = strip_deimaged_user_boilerplate(
            "[MODE: FAST_ACTION]\n"
            "Initial screenshot seq=2 captured at 10:00:02.000.\n"
            "Screenshot resolution: 1280x720 pixels.\n"
            "Previous action: click 302 202 -> OK\n"
            "Inspect the latest screenshot and stream updates.",
            archived_seqs="2",
        )
        assert "[archived img seq=2 in history.txt]" in single_cleaned, single_cleaned
        assert "(recall_history seq 2-2)" in single_cleaned, single_cleaned
        single_turn = MemoryTurn(role="user", text=single_cleaned, frame=None, ts=1700000002.0)
        single_snip = compact_turn_snippet_high_snr(single_turn)
        assert "[img seq=2]" in single_snip, single_snip
        assert "recall_history seq 2-2" not in single_snip, single_snip
        assert "[archived img seq=" not in single_snip, single_snip

        multi_cleaned = strip_deimaged_user_boilerplate(
            "[MODE: FAST_ACTION]\n"
            "Screenshot resolution: 1280x720 pixels.\n"
            "Previous action: drag 100 100 300 300 -> OK\n"
            "Inspect the latest screenshot and stream updates.",
            archived_seqs="12,13",
        )
        assert "[archived img seq=12,13 in history.txt]" in multi_cleaned, multi_cleaned
        assert "(recall_history seq 12-13)" in multi_cleaned, multi_cleaned
        multi_turn = MemoryTurn(role="user", text=multi_cleaned, frame=None, ts=1700000013.0)
        multi_snip = compact_turn_snippet_high_snr(multi_turn)
        assert "[img seq=12,13]" in multi_snip, multi_snip
        assert "recall_history seq 12-13" not in multi_snip, multi_snip

        parsed_rec = parse_recall_directive("recall_history seq 12-13")
        assert parsed_rec is not None and parsed_rec["range_kind"] == "seq", parsed_rec
        assert parsed_rec["range_start"] == 12 and parsed_rec["range_end"] == 13, parsed_rec

        # 21b. FoldBlock immutability ("Fold Once") & Tier-1 -> Tier-2 Pagoda promotion (no FIFO head-dropping).
        pagoda_cfg = ContextConfig(
            max_tokens=48000,
            reserve_output_tokens=2000,  # input_budget = 46,000
            evict_high_ratio=0.90,
            rollover_idle_ratio=0.85,
            evict_target_ratio=0.80,
            pin_prefix_tokens=1600,
            keep_initial_frame=True,
            image_token_estimate=900,
            max_summary_chars=DEFAULT_MAX_SUMMARY_CHARS,
        )
        prev_mgr_bridge = hb.DEFAULT_PLUGIN_MANAGER.active_bridge
        hb.DEFAULT_PLUGIN_MANAGER.active_bridge = types.SimpleNamespace(
            desktop_perception_enabled=False,
            goal_text="",
            goal_state="",
            session=None,
        )
        try:
            pmem = SharedKVCacheMemory32K("Immutable system prompt for pagoda test.", pagoda_cfg)
            pmem.append_user(
                "[MODE: FAST_ACTION]\nUser request (text): 批量导出月度报表并核验\nInitial screenshot seq=1\nStep: 1/400",
                frame=_mk_fr(1),
                pinned=True,
                ts=1700000001.0,
            )
            pmem.append_assistant('open_app "ReportTool"', ts=1700000001.2)

            # Early unpinned Step 2 with critical user instruction & early dead-end error + frame seq=2.
            pmem.append_user(
                "[MODE: FAST_ACTION]\n"
                "Timestamp: 10:00:02.000\n"
                "Immediate User Instruction: 记住严禁点击右上角关闭按钮，遇到弹窗按 Esc\n"
                "Previous action: click 880 42 -> ERR(admin_denied_early)\n"
                "Screenshot resolution: 1280x720 pixels.\n"
                "Step: 2/400\n"
                "Inspect the latest screenshot and stream updates.",
                frame=_mk_fr(2),
                ts=1700000002.0,
            )
            pmem.append_assistant("press escape", ts=1700000002.2)

            # Push steps until 1st Stage-2 eviction creates FoldBlock #1 (Tier-1).
            filler_goal = "持续批量处理导出队列并保持跨页面筛选条件稳定一致不丢失前置约束" * 3
            first_fold_snapshot: tuple[FoldBlock, str] | None = None
            second_fold_verified = False
            step_cur = 3
            for step_cur in range(3, 380):
                dense_u = (
                    "[MODE: FAST_ACTION]\n"
                    f"Timestamp: 10:{(step_cur // 60) % 60:02d}:{step_cur % 60:02d}.000\n"
                    f"Goal: {filler_goal}\n"
                    "Screenshot resolution: 1280x720 pixels.\n"
                    f"Step: {step_cur}/400\n"
                    f"Previous action: click {200 + (step_cur % 500)} {300 + (step_cur % 200)} -> ERR(temp_retry_{step_cur})\n"
                    f"[Action Feedback] Temporary retry status #{step_cur} on export queue.\n"
                    "Inspect the latest screenshot and stream updates."
                )
                ev = pmem.append_user(
                    dense_u,
                    frame=_mk_fr(step_cur) if step_cur <= 24 else None,
                    ts=1700000000.0 + step_cur,
                )
                if step_cur % 2 == 0:
                    pmem.append_assistant(
                        json.dumps({
                            "task_completed": False,
                            "should_continue": True,
                            "next_action_plan": f"retry export batch {step_cur} after waiting for queue",
                        }, ensure_ascii=False),
                        ts=1700000000.2 + step_cur,
                    )
                else:
                    pmem.append_assistant(f"click {210 + (step_cur % 400)} 400", ts=1700000000.2 + step_cur)

                if ev and pmem._pf_fold_blocks:
                    if first_fold_snapshot is None:
                        b1 = pmem._pf_fold_blocks[0]
                        assert b1.tier == 1 and b1.distilled is False, b1
                        first_fold_snapshot = (b1, b1.summary)
                    elif not second_fold_verified and pmem._pf_fold_blocks[0] is first_fold_snapshot[0]:
                        assert pmem._pf_fold_blocks[0].summary == first_fold_snapshot[1], (
                            "Existing Tier-1 FoldBlock was rewritten instead of folded once!"
                        )
                        second_fold_verified = True

            assert first_fold_snapshot is not None, "Expected Stage-2 fold to produce FoldBlock #1"
            assert second_fold_verified, "Expected 2nd fold to preserve Block #1 identity & summary (Fold Once)"
            assert any(b.tier == 2 for b in pmem._pf_fold_blocks), (
                f"Expected Pagoda promotion to Tier-2, got tiers={[b.tier for b in pmem._pf_fold_blocks]}"
            )
            summary_turn_p = next(t for t in pmem._turns if t.tag == "compaction_summary_user")
            assert len(summary_turn_p.text) <= DEFAULT_MAX_SUMMARY_CHARS, len(summary_turn_p.text)
            assert "记住严禁点击右上角关闭按钮，遇到弹窗按 Esc" in summary_turn_p.text, summary_turn_p.text
            assert "ERR(admin_denied_early)" in summary_turn_p.text, summary_turn_p.text
            assert "ERR(admin_denied_early) (x" not in summary_turn_p.text, summary_turn_p.text
            tier2_blocks = [b for b in pmem._pf_fold_blocks if b.tier == 2]
            assert any("recall_history seq " in b.header() for b in tier2_blocks), (
                f"Expected recall_history seq A-B pointer in Tier-2 header: {[b.header() for b in tier2_blocks]}"
            )

            # Verify `mem.clear()` resets FoldBlock state cleanly.
            clear_mem = SharedKVCacheMemory32K("Sys.", pagoda_cfg)
            clear_mem._pf_fold_blocks.append(first_fold_snapshot[0])
            clear_mem._pf_next_block_id = 9
            clear_mem.clear()
            assert clear_mem._pf_fold_blocks == [] and clear_mem._pf_next_block_id == 1

            # 21c. Slow-Brain async bypass KEEP/DROP distillation & automatic lossless fallback.
            def _make_seeded_fold_mem(sys_text: str) -> SharedKVCacheMemory32K:
                m = SharedKVCacheMemory32K(sys_text, pagoda_cfg)
                m._turns.append(
                    MemoryTurn(role="user", text="Initial task", frame=_mk_fr(1), pinned=True, ts=1700000001.0)
                )
                m._turns.append(MemoryTurn(role="assistant", text='open_app "Export"', ts=1700000001.2))
                blk = FoldBlock(
                    block_id=1,
                    tier=2,
                    ts_start="10:00:02.000",
                    ts_end="10:03:10.000",
                    seq_start=2,
                    seq_end=24,
                    turn_count=16,
                    summary=(
                        "- [User] Immediate User Instruction: 记住严禁点击右上角关闭按钮，遇到弹窗按 Esc\n"
                        "- [DeadEnd/Err] Previous action: click 880 42 -> ERR(admin_denied_early)"
                    ),
                    raw_snippets=[
                        "- [10:00:02.000] (user) [img seq=2]: Immediate User Instruction: 记住严禁点击右上角关闭按钮，遇到弹窗按 Esc | Previous action: click 880 42 -> ERR(admin_denied_early)",
                        "- [10:01:00.000] (assistant): [Slow Reflect: continue] switch to export tab",
                    ],
                    distilled=False,
                )
                m._pf_fold_blocks = [blk]
                m._pf_next_block_id = 2
                m._turns.extend(m._build_compaction_pair())
                return m

            # Case 1: DualBrainRouterLLM + fast stub + slow stub implementing `distill_fold_block`.
            class _FastZeroCallStub:
                def __init__(self, cfg_obj: Any) -> None:
                    self.cfg = cfg_obj
                    self.fast_calls = 0
                    self.reflect_calls = 0
                    self.distill_calls = 0
                    self.last_usage: dict[str, Any] = {}
                    self.last_ttft_ms: float | None = None

                async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                    self.fast_calls += 1
                    yield "noop\n"

                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    self.reflect_calls += 1
                    return LLMCallResult(
                        content='{"task_completed": false, "should_continue": true, "next_action_plan": "check export"}',
                        usage={"prompt_tokens": 111, "completion_tokens": 12},
                    )

                async def distill_fold_block(self, messages: list[dict[str, Any]], *, goal: str = "") -> dict[str, str]:
                    self.distill_calls += 1
                    return {"summary": "KEEP_STUB"}

                async def aclose(self) -> None:
                    return None

            class _SlowDistillStub:
                def __init__(self, cfg_obj: Any) -> None:
                    self.cfg = cfg_obj
                    self.reflect_calls = 0
                    self.distill_calls = 0
                    self.seen_distill_msgs: list[list[dict[str, Any]]] = []
                    self.last_usage: dict[str, Any] = {}
                    self.last_ttft_ms: float | None = None

                async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                    raise AssertionError("Slow slot must not handle fast action")

                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    self.reflect_calls += 1
                    return LLMCallResult(
                        content='{"task_completed": false, "should_continue": true, "next_action_plan": "continue export"}',
                        usage={"prompt_tokens": 222, "completion_tokens": 18},
                    )

                async def distill_fold_block(self, messages: list[dict[str, Any]], *, goal: str = "") -> dict[str, str]:
                    self.distill_calls += 1
                    self.seen_distill_msgs.append(messages)
                    return {
                        "summary": "保留口令：严禁点击右上角关闭按钮、弹窗按Esc；死胡同：ERR(admin_denied_early)；里程碑：已切换至导出页"
                    }

                async def aclose(self) -> None:
                    return None

            f_cfg = LLMConfig(dialect="deepseek", base_url="http://127.0.0.1:8000/v1", model="fast-m", api_key_value="k_f")
            s_cfg = LLMConfig(dialect="deepseek", base_url="https://api.example.invalid/v1", model="slow-m", api_key_value="k_s")
            fast_stub = _FastZeroCallStub(f_cfg)
            slow_stub = _SlowDistillStub(s_cfg)
            router_stub = DualBrainRouterLLM(fast_stub, slow_llm=slow_stub, slow_enabled=True, slow_reasoning_effort="low")
            mem_c1 = _make_seeded_fold_mem("Immutable system prompt c1.")
            orig_sys_c1 = mem_c1.system_prompt
            ref_c1 = PostActionReflector(router_stub)
            await ref_c1.evaluate(
                goal="批量导出月度报表",
                step=25,
                action_results=[],
                memory=mem_c1,
                post_action_frame=_mk_fr(25),
                history_path="history.txt",
            )
            assert fast_stub.fast_calls == 0 and fast_stub.reflect_calls == 0 and fast_stub.distill_calls == 0
            assert slow_stub.reflect_calls == 1, f"reflect_calls polluted: {slow_stub.reflect_calls}"
            assert slow_stub.distill_calls == 1, f"Expected 1 slow distill call, got {slow_stub.distill_calls}"
            assert mem_c1.system_prompt == orig_sys_c1
            assert mem_c1._pf_fold_blocks[0].distilled is True
            assert all("KEEP (highest priority)" not in t.text for t in mem_c1._turns), "Distill prompt leaked into memory!"
            c1_summary_txt = next(t.text for t in mem_c1._turns if t.tag == "compaction_summary_user")
            assert "[Block #1 | Tier-2 | 10:00:02.000..10:03:10.000 | recall_history seq 2-24]" in c1_summary_txt
            assert "已切换至导出页" in c1_summary_txt
            assert mem_c1.needs_prefill is True

            # Case 2: Real `UnifiedDualModeLLM` slow client via `httpx.MockTransport`.
            captured_http_payloads: list[dict[str, Any]] = []

            def _mock_slow_handler(request: httpx.Request) -> httpx.Response:
                body = json.loads(request.content.decode("utf-8"))
                captured_http_payloads.append(body)
                sys_content = str((body.get("messages") or [{}])[0].get("content") or "")
                if "memory compactor" in sys_content:
                    assert body.get("stream") is False
                    for msg in body.get("messages") or []:
                        if isinstance(msg.get("content"), list):
                            assert all(p.get("type") != "image_url" for p in msg["content"] if isinstance(p, dict))
                    return httpx.Response(
                        200,
                        json={
                            "choices": [
                                {
                                    "message": {
                                        "role": "assistant",
                                        "content": json.dumps(
                                            {"summary": "保留口令：弹窗按Esc；死胡同：ERR(admin_denied_early)；里程碑：已进入导出页"},
                                            ensure_ascii=False,
                                        ),
                                    }
                                }
                            ],
                            "usage": {"prompt_tokens": 999, "completion_tokens": 44},
                        },
                    )
                return httpx.Response(
                    200,
                    json={
                        "choices": [
                            {
                                "message": {
                                    "role": "assistant",
                                    "content": '{"task_completed": false, "should_continue": true, "next_action_plan": "verify export"}',
                                }
                            }
                        ],
                        "usage": {"prompt_tokens": 333, "completion_tokens": 29},
                    },
                )

            http_slow_cfg = LLMConfig(
                dialect="deepseek",
                base_url="https://api.example.invalid/v1",
                model="deepseek-chat",
                api_key_value="sk-slow-http-test",
                timeout_s=8.0,
            )
            async with httpx.AsyncClient(transport=httpx.MockTransport(_mock_slow_handler)) as mock_client:
                slow_http_llm = UnifiedDualModeLLM(http_slow_cfg, http_client=mock_client, session_id="s_http_test")
                slow_http_llm._dedup_checked = True
                fast_stub2 = _FastZeroCallStub(f_cfg)
                router_http = DualBrainRouterLLM(fast_stub2, slow_llm=slow_http_llm, slow_enabled=True)
                mem_c2 = _make_seeded_fold_mem("Immutable system prompt c2.")
                ref_c2 = PostActionReflector(router_http)
                await ref_c2.evaluate(
                    goal="批量导出月度报表",
                    step=26,
                    action_results=[],
                    memory=mem_c2,
                    post_action_frame=_mk_fr(26),
                    history_path="history.txt",
                )
                assert fast_stub2.fast_calls == 0 and fast_stub2.distill_calls == 0
                assert len(captured_http_payloads) == 2, f"Expected reflect + distill HTTP calls, got {len(captured_http_payloads)}"
                assert slow_http_llm.last_usage.get("prompt_tokens") == 333, (
                    f"Bypass distillation overwrote slow_http_llm.last_usage: {slow_http_llm.last_usage}"
                )
                assert mem_c2._pf_fold_blocks[0].distilled is True
                c2_summary_txt = next(t.text for t in mem_c2._turns if t.tag == "compaction_summary_user")
                assert "已进入导出页" in c2_summary_txt

            # Case 3: Timeout / HTTP 500 fallback keeps deterministic FoldBlock with zero crash.
            class _FailingDistillStub(_SlowDistillStub):
                async def distill_fold_block(self, messages: list[dict[str, Any]], *, goal: str = "") -> dict[str, str]:
                    self.distill_calls += 1
                    raise TimeoutError("simulated slow-brain distill timeout")

            fail_stub = _FailingDistillStub(s_cfg)
            router_fail = DualBrainRouterLLM(_FastZeroCallStub(f_cfg), slow_llm=fail_stub, slow_enabled=True)
            mem_c3 = _make_seeded_fold_mem("Immutable system prompt c3.")
            orig_c3_summary = mem_c3._pf_fold_blocks[0].summary
            await PostActionReflector(router_fail).evaluate(
                goal="批量导出月度报表",
                step=27,
                action_results=[],
                memory=mem_c3,
                post_action_frame=_mk_fr(27),
                history_path="history.txt",
            )
            assert fail_stub.distill_calls == 1
            assert mem_c3._pf_fold_blocks[0].distilled is False
            assert mem_c3._pf_fold_blocks[0].summary == orig_c3_summary

            def _http_500_handler(request: httpx.Request) -> httpx.Response:
                body = json.loads(request.content.decode("utf-8"))
                sys_content = str((body.get("messages") or [{}])[0].get("content") or "")
                if "memory compactor" in sys_content:
                    return httpx.Response(500, json={"error": "upstream overloaded"})
                return httpx.Response(
                    200,
                    json={
                        "choices": [
                            {
                                "message": {
                                    "role": "assistant",
                                    "content": '{"task_completed": false, "should_continue": true, "next_action_plan": "retry"}',
                                }
                            }
                        ],
                        "usage": {"prompt_tokens": 100, "completion_tokens": 10},
                    },
                )

            async with httpx.AsyncClient(transport=httpx.MockTransport(_http_500_handler)) as mock_500:
                slow_500 = UnifiedDualModeLLM(http_slow_cfg, http_client=mock_500, session_id="s_http_500")
                slow_500._dedup_checked = True
                mem_c4 = _make_seeded_fold_mem("Immutable system prompt c4.")
                orig_c4_summary = mem_c4._pf_fold_blocks[0].summary
                await PostActionReflector(DualBrainRouterLLM(_FastZeroCallStub(f_cfg), slow_llm=slow_500, slow_enabled=True)).evaluate(
                    goal="批量导出月度报表",
                    step=28,
                    action_results=[],
                    memory=mem_c4,
                    post_action_frame=_mk_fr(28),
                    history_path="history.txt",
                )
                assert mem_c4._pf_fold_blocks[0].distilled is False
                assert mem_c4._pf_fold_blocks[0].summary == orig_c4_summary

            # 21d. Audit regression suite: [C-1]~[C-2], [H-1]~[H-5], [M-1]~[M-4], [L-1]~[L-2].
            from plugins.memory_compaction import (
                MAX_BLOCK_DISTILL_ATTEMPTS,
                _build_fold_distill_messages,
                _build_tier2_deterministic_summary,
                _build_tier2_raw_snippets,
                _classify_clause_priority,
                _effective_max_summary_chars,
                _extract_turn_seq_ints,
                _parse_distilled_summary,
                _resolve_slow_distill_target,
            )

            # [C-1] Odd-length pin_prefix_tokens boundary on append_user must preserve strict role alternation.
            c1_cfg = ContextConfig(
                max_tokens=4096,
                reserve_output_tokens=512,  # input_budget = 3584
                evict_high_ratio=0.70,
                rollover_idle_ratio=0.65,
                evict_target_ratio=0.40,
                pin_prefix_tokens=400,
                keep_initial_frame=False,
            )
            c1_mem = SharedKVCacheMemory32K("Sys.", c1_cfg)
            for idx_c1 in range(1, 30):
                c1_mem.append_user(
                    f"Step {idx_c1}: " + ("表格数据录入校验操作记录 " * 4),
                    frame=None,
                    ts=1700000000.0 + idx_c1,
                )
                if idx_c1 < 29:
                    c1_mem.append_assistant(f"click {100 + idx_c1} 200", ts=1700000000.2 + idx_c1)
            # Also explicitly construct exact odd pin_end splitting (U_{k-1}, A_{k-1}) and trigger eviction.
            odd_cfg = ContextConfig(
                max_tokens=4096,
                reserve_output_tokens=2048,  # input_budget = 2048
                evict_high_ratio=0.50,
                rollover_idle_ratio=0.45,
                evict_target_ratio=0.30,
                pin_prefix_tokens=450,
                keep_initial_frame=False,
            )
            odd_mem = SharedKVCacheMemory32K("S", odd_cfg)
            odd_mem._turns = [
                MemoryTurn(role="user", text="a" * 160, ts=1700000001.0),
                MemoryTurn(role="assistant", text="b" * 160, ts=1700000001.2),
                MemoryTurn(role="user", text="c" * 160, ts=1700000002.0),
                MemoryTurn(role="assistant", text="d" * 160, ts=1700000002.2),
                MemoryTurn(role="user", text="e" * 160, ts=1700000003.0),
                MemoryTurn(role="assistant", text="f" * 160, ts=1700000003.2),
            ]
            odd_mem.append_user("g" * 2400, frame=None, ts=1700000004.0)
            for m_chk in (c1_mem, odd_mem):
                r_seq = [m["role"] for m in m_chk.messages()]
                assert r_seq[0] == "system", r_seq
                assert all(r_seq[i] != r_seq[i - 1] for i in range(2, len(r_seq))), f"Role alternation violated: {r_seq}"

            # [C-2a] Pre-fold with has_summary=False & pin_prefix_tokens>0 must NOT invert chronology.
            pf_cfg = ContextConfig(
                max_tokens=8192,
                reserve_output_tokens=512,  # input_budget = 7680
                evict_high_ratio=0.90,
                rollover_idle_ratio=0.85,
                evict_target_ratio=0.50,
                pin_prefix_tokens=1800,
                keep_initial_frame=True,
                image_token_estimate=100,
            )
            pf_mem = SharedKVCacheMemory32K("Sys.", pf_cfg)
            pf_mem._turns.append(MemoryTurn(role="user", text="Opening", frame=_mk_fr(1), pinned=True, ts=1700000001.0))
            pf_mem._turns.append(MemoryTurn(role="assistant", text="open", ts=1700000001.2))
            for pi in range(12):
                pf_mem._turns.append(MemoryTurn(role="user", text=f"OldBig_{pi}: " + ("长文本旧历史记录内容 " * 14), ts=1700000010.0 + pi))
                pf_mem._turns.append(MemoryTurn(role="assistant", text=f"click 10 {pi}", ts=1700000010.2 + pi))
            for ti in range(4):
                pf_mem._turns.append(MemoryTurn(role="user", text=f"TinyNew_{ti}", ts=1700000050.0 + ti))
                pf_mem._turns.append(MemoryTurn(role="assistant", text=f"ok_{ti}", ts=1700000050.2 + ti))
            for ri in range(4):
                pf_mem._turns.append(MemoryTurn(role="user", text=f"Tail_{ri}: " + ("末尾补量 " * 20), ts=1700000080.0 + ri))
                pf_mem._turns.append(MemoryTurn(role="assistant", text=f"tail_ok_{ri}", ts=1700000080.2 + ri))
            pf_mem._turns.append(MemoryTurn(role="user", text="FinalPad: " + ("填充 " * 900), ts=1700000090.0))
            pf_mem._turns.append(MemoryTurn(role="assistant", text="pad_ok", ts=1700000090.2))
            pf_expected_pin_end = pf_mem._pinned_prefix_end_index()
            pf_stub = _SlowDistillStub(s_cfg)
            await PostActionReflector(DualBrainRouterLLM(_FastZeroCallStub(f_cfg), slow_llm=pf_stub, slow_enabled=True)).evaluate(
                goal="预折叠时序校验",
                step=40,
                action_results=[],
                memory=pf_mem,
                post_action_frame=None,
                history_path="history.txt",
            )
            pf_sum_idx = next(i for i, t in enumerate(pf_mem._turns) if t.tag == "compaction_summary_user")
            assert pf_sum_idx == pf_expected_pin_end, (
                f"Summary moved past original pin_end (chronology inversion): idx={pf_sum_idx}, expected={pf_expected_pin_end}"
            )
            tiny0_idx = next(i for i, t in enumerate(pf_mem._turns) if "TinyNew_0" in t.text)
            assert pf_sum_idx < tiny0_idx, f"Summary inserted after TinyNew_0: sum={pf_sum_idx}, tiny0={tiny0_idx}"
            pf_roles = [m["role"] for m in pf_mem.messages()]
            assert all(pf_roles[i] != pf_roles[i - 1] for i in range(2, len(pf_roles))), pf_roles

            # [C-2b] CancelledError during pre-fold distillation keeps atomic summary_pair & stats.
            class _CancelDistillStub(_SlowDistillStub):
                async def distill_fold_block(self, messages: list[dict[str, Any]], *, goal: str = "") -> dict[str, str]:
                    self.distill_calls += 1
                    raise asyncio.CancelledError()

            cancel_mem = SharedKVCacheMemory32K("Sys.", pf_cfg)
            cancel_mem._turns.append(MemoryTurn(role="user", text="Opening", frame=_mk_fr(1), pinned=True, ts=1700000001.0))
            cancel_mem._turns.append(MemoryTurn(role="assistant", text="open", ts=1700000001.2))
            for pi in range(14):
                cancel_mem._turns.append(MemoryTurn(role="user", text=f"CancelOld_{pi}: " + ("旧历史填充 " * 20), ts=1700000010.0 + pi))
                cancel_mem._turns.append(MemoryTurn(role="assistant", text=f"click 10 {pi}", ts=1700000010.2 + pi))
            cancel_mem._turns.append(MemoryTurn(role="user", text="BigPad: " + ("填" * 2800), ts=1700000090.0))
            cancel_mem._turns.append(MemoryTurn(role="assistant", text="ok", ts=1700000090.2))
            got_cancel = False
            try:
                await PostActionReflector(
                    DualBrainRouterLLM(_FastZeroCallStub(f_cfg), slow_llm=_CancelDistillStub(s_cfg), slow_enabled=True)
                ).evaluate(
                    goal="取消原子性",
                    step=41,
                    action_results=[],
                    memory=cancel_mem,
                    post_action_frame=None,
                    history_path="history.txt",
                )
            except asyncio.CancelledError:
                got_cancel = True
            assert got_cancel is True
            c_st = cancel_mem.stats()
            assert c_st["has_compaction_summary"] is True and c_st["prefix_epoch"] >= 1 and c_st["needs_prefill"] is True, c_st
            c_roles = [m["role"] for m in cancel_mem.messages()]
            assert all(c_roles[i] != c_roles[i - 1] for i in range(2, len(c_roles))), c_roles

            # [M-4] Concurrent memory.clear() inside distill_fold_block must NOT re-inject orphan summary.
            clr_mem_box: list[SharedKVCacheMemory32K] = []

            class _ClearingDistillStub(_SlowDistillStub):
                async def distill_fold_block(self, messages: list[dict[str, Any]], *, goal: str = "") -> dict[str, str]:
                    clr_mem_box[0].clear()
                    return {"summary": "stale distilled summary"}

            clr_mem = _make_seeded_fold_mem("Sys clear race.")
            clr_mem_box.append(clr_mem)
            await PostActionReflector(
                DualBrainRouterLLM(_FastZeroCallStub(f_cfg), slow_llm=_ClearingDistillStub(s_cfg), slow_enabled=True)
            ).evaluate(
                goal="clear竞态",
                step=42,
                action_results=[],
                memory=clr_mem,
                post_action_frame=None,
                history_path="history.txt",
            )
            assert clr_mem._turns == [] and clr_mem._pf_fold_blocks == [], (
                f"Orphan summary injected after concurrent clear(): turns={len(clr_mem._turns)}, blocks={len(clr_mem._pf_fold_blocks)}"
            )

            # [H-1] Mixed [1xTier-2, 1xTier-1] over budget must merge cleanly with ZERO epoch thrash.
            h1_cfg = ContextConfig(max_tokens=48000, reserve_output_tokens=2000, max_summary_chars=600)
            h1_mem = SharedKVCacheMemory32K("Sys h1.", h1_cfg)
            h1_mem._pf_fold_blocks = [
                FoldBlock(
                    block_id=1, tier=2, ts_start="10:00:01.000", ts_end="10:01:00.000",
                    seq_start=1, seq_end=5, turn_count=8,
                    summary="- [User] Immediate User Instruction: 禁止关闭主窗口\n" + ("- [Milestone] 阶段甲完成_" * 16),
                    raw_snippets=["- [User] Immediate User Instruction: 禁止关闭主窗口", "- [Milestone] 阶段甲完成"],
                    distilled=False,
                ),
                FoldBlock(
                    block_id=2, tier=1, ts_start="10:01:01.000", ts_end="10:02:00.000",
                    seq_start=6, seq_end=9, turn_count=6,
                    summary="- [DeadEnd/Err] Previous action: click 1 2 -> ERR(h1_blk2_err)\n" + ("- [Milestone] 阶段乙推进_" * 16),
                    raw_snippets=["- [DeadEnd/Err] Previous action: click 1 2 -> ERR(h1_blk2_err)", "- [Milestone] 阶段乙推进"],
                    distilled=False,
                ),
            ]
            h1_mem._pf_next_block_id = 3
            h1_mem._turns.extend(h1_mem._build_compaction_pair())
            assert len(h1_mem._pf_fold_blocks) == 1 and h1_mem._pf_fold_blocks[0].tier == 2, h1_mem._pf_fold_blocks
            h1_sum_turn = next(t for t in h1_mem._turns if t.tag == "compaction_summary_user")
            assert len(h1_sum_turn.text) <= 600, len(h1_sum_turn.text)
            assert "禁止关闭主窗口" in h1_sum_turn.text and "h1_blk2_err" in h1_sum_turn.text, h1_sum_turn.text
            h1_noop_stub = _SlowDistillStub(s_cfg)
            h1_noop_stub.distill_fold_block = None  # type: ignore[assignment]
            h1_mem._pf_fold_blocks[0].distilled = True
            ep_before_h1 = h1_mem.prefix_epoch
            h1_ref_stub = _SlowDistillStub(s_cfg)
            await PostActionReflector(DualBrainRouterLLM(_FastZeroCallStub(f_cfg), slow_llm=h1_ref_stub, slow_enabled=True)).evaluate(
                goal="h1 epoch", step=43, action_results=[], memory=h1_mem, post_action_frame=None, history_path="history.txt"
            )
            assert h1_mem.prefix_epoch == ep_before_h1, f"Epoch thrashed: {ep_before_h1} -> {h1_mem.prefix_epoch}"

            # [H-2] Source-aware P0 classifier must NOT promote slow plans, warnings, or errors into P0.
            assert _classify_clause_priority("[Slow Reflect: continue] Do not click cancel; 下一步必须等待") == 2
            assert _classify_clause_priority("[Screen Diff] WARNING: Do NOT set task_completed=true") == 1
            assert _classify_clause_priority("Previous action: click 1 2 -> ERR(步骤5必须重试)") == 1
            assert _classify_clause_priority("Immediate User Instruction: 严禁点击删除按钮") == 0
            h2_blocks = [
                FoldBlock(
                    block_id=1, tier=1, ts_start="10:00:01.000", ts_end="10:00:30.000",
                    seq_start=1, seq_end=3, turn_count=6,
                    summary="",
                    raw_snippets=[
                        "- [10:00:01.000] (user): Immediate User Instruction: 严禁点击删除按钮",
                        "- [10:00:05.000] (assistant): [Slow Reflect: continue] Do not click cancel; 下一步必须等待",
                        "- [10:00:08.000] (user): [Screen Diff] WARNING: Do NOT set task_completed=true",
                        "- [10:00:12.000] (user): Previous action: click 1 2 -> ERR(步骤5必须重试)",
                    ],
                )
            ]
            h2_sum = _build_tier2_deterministic_summary(h2_blocks, target_chars=720)
            assert "- [User] Immediate User Instruction: 严禁点击删除按钮" in h2_sum, h2_sum
            assert "- [User] [Slow Reflect:" not in h2_sum, h2_sum
            assert "- [User] [Screen Diff]" not in h2_sum, h2_sum
            assert "- [DeadEnd/Err] Previous action: click 1 2 -> ERR(步骤5必须重试)" in h2_sum, h2_sum

            # [H-3] Distilled block Tier-2 merge preserves natural-language milestones & avoids error double-count.
            h3_blocks = [
                FoldBlock(
                    block_id=1, tier=1, ts_start="10:00:01.000", ts_end="10:00:30.000",
                    seq_start=1, seq_end=4, turn_count=6,
                    summary="保留口令：严禁点关闭；死胡同：ERR(admin_denied_early)；已成功导出 3 份 CSV",
                    raw_snippets=[
                        "- [10:00:01.000] (user): Immediate User Instruction: 严禁点关闭 | Previous action: click 10 10 -> ERR(admin_denied_early)"
                    ],
                    distilled=True,
                ),
                FoldBlock(
                    block_id=2, tier=1, ts_start="10:00:31.000", ts_end="10:01:00.000",
                    seq_start=5, seq_end=8, turn_count=6,
                    summary="- [DeadEnd/Err] Previous action: click 20 20 -> ERR(timeout_b2)",
                    raw_snippets=["- [10:00:31.000] (user): Previous action: click 20 20 -> ERR(timeout_b2)"],
                    distilled=False,
                ),
            ]
            h3_t2_sum = _build_tier2_deterministic_summary(h3_blocks, target_chars=720)
            h3_t2_snips = _build_tier2_raw_snippets(h3_blocks)
            h3_t2_blk = FoldBlock(
                block_id=3, tier=2, ts_start="10:00:01.000", ts_end="10:01:00.000",
                seq_start=1, seq_end=8, turn_count=12, summary=h3_t2_sum, raw_snippets=h3_t2_snips,
            )
            h3_distill_prompt = _build_fold_distill_messages(h3_t2_blk, goal="导出CSV")[1]["content"]
            assert "已成功导出 3 份 CSV" in h3_t2_sum, h3_t2_sum
            assert any("已成功导出 3 份 CSV" in s for s in h3_t2_snips), h3_t2_snips
            assert "已成功导出 3 份 CSV" in h3_distill_prompt, h3_distill_prompt
            assert "ERR(admin_denied_early) (x" not in h3_t2_sum, h3_t2_sum

            # [H-4] Tool stdout containing `[archived img seq=9999]` & `?,12` mixed frame seq.
            h4_bash_raw = (
                "[MODE: LOW_THINK_REFLECT]\n"
                "Goal: 检查归档日志\n"
                "[BASH TOOL RESULT]\n"
                "exit_code=0\n"
                "stdout:\n"
                "[archived img seq=9999 in history.txt]\n"
                "Screenshot resolution: 1920x1080 from log\n"
                "Return strict JSON with exact keys: task_completed, should_continue, next_action_plan."
            )
            h4_cleaned = strip_deimaged_user_boilerplate(h4_bash_raw, archived_seqs="5")
            assert "[archived img seq=9999 in history.txt]" in h4_cleaned, h4_cleaned
            assert "Screenshot resolution: 1920x1080 from log" in h4_cleaned, h4_cleaned
            assert "[archived img seq=5 in history.txt] (recall_history seq 5-5)" in h4_cleaned, h4_cleaned
            h4_turn = MemoryTurn(role="user", text=h4_cleaned, frame=None, ts=1700000005.0)
            assert "[img seq=5]" in compact_turn_snippet_high_snr(h4_turn), compact_turn_snippet_high_snr(h4_turn)
            assert _extract_turn_seq_ints(h4_turn) == [5], _extract_turn_seq_ints(h4_turn)

            h4_q12_cleaned = strip_deimaged_user_boilerplate(
                "[MODE: FAST_ACTION]\nPrevious action: click 10 20 -> OK", archived_seqs="?,12"
            )
            h4_q12_turn = MemoryTurn(role="user", text=h4_q12_cleaned, frame=None, ts=1700000012.0)
            assert "[img seq=12]" in compact_turn_snippet_high_snr(h4_q12_turn), compact_turn_snippet_high_snr(h4_q12_turn)
            assert _extract_turn_seq_ints(h4_q12_turn) == [12], _extract_turn_seq_ints(h4_q12_turn)

            # [H-5] & [L-2] & tiny max_summary_chars=400 hard cap.
            tiny_cfg = ContextConfig(max_tokens=48000, reserve_output_tokens=2000, max_summary_chars=400)
            tiny_mem = SharedKVCacheMemory32K("Sys tiny.", tiny_cfg)
            tiny_mem._pf_fold_blocks = [
                FoldBlock(
                    block_id=1, tier=2, ts_start="10:00:01.000", ts_end="10:05:00.000",
                    seq_start=1, seq_end=10, turn_count=20,
                    summary="\n".join(f"- [User] Immediate User Instruction: 长期规则第{i}条不要破坏" for i in range(15)),
                    raw_snippets=[],
                )
            ]
            tiny_pair = tiny_mem._build_compaction_pair()
            assert len(tiny_pair[0].text) <= 400, len(tiny_pair[0].text)

            cfg_toml = ContextConfig()
            cfg_toml.max_summary_chars = 3200
            _ = SharedKVCacheMemory32K("Sys.", cfg_toml)
            assert cfg_toml.max_summary_chars == 3200, f"Explicit TOML 3200 overwritten: {cfg_toml.max_summary_chars}"

            mem_256k = SharedKVCacheMemory32K("Sys.", ContextConfig(max_tokens=262144, reserve_output_tokens=4096))
            assert _effective_max_summary_chars(mem_256k) > 4800, _effective_max_summary_chars(mem_256k)

            # [M-2] `<think>` stripping, non-JSON HTTP 200 retry cap, & [M-4] default unconfigured LLMConfig skip.
            assert _parse_distilled_summary('<think>internal CoT {"summary":"wrong"}</think>{"summary": "蒸馏成功结论"}') == "蒸馏成功结论"
            assert _resolve_slow_distill_target(PostActionReflector(UnifiedDualModeLLM(LLMConfig()))) == (None, "")

            bad_http_hits = [0]

            def _bad_html_handler(request: httpx.Request) -> httpx.Response:
                body = json.loads(request.content.decode("utf-8"))
                sys_c = str((body.get("messages") or [{}])[0].get("content") or "")
                if "memory compactor" in sys_c:
                    bad_http_hits[0] += 1
                    return httpx.Response(200, text="<html>502 Bad Gateway</html>")
                return httpx.Response(
                    200,
                    json={
                        "choices": [{"message": {"role": "assistant", "content": '{"task_completed": false, "should_continue": true, "next_action_plan": "go"}'}}],
                        "usage": {"prompt_tokens": 50, "completion_tokens": 5},
                    },
                )

            async with httpx.AsyncClient(transport=httpx.MockTransport(_bad_html_handler)) as mock_bad:
                slow_bad = UnifiedDualModeLLM(http_slow_cfg, http_client=mock_bad, session_id="s_http_bad")
                slow_bad._dedup_checked = True
                mem_bad = _make_seeded_fold_mem("Sys bad html.")
                ref_bad = PostActionReflector(DualBrainRouterLLM(_FastZeroCallStub(f_cfg), slow_llm=slow_bad, slow_enabled=True))
                for step_bad in (50, 51, 52):
                    await ref_bad.evaluate(
                        goal="防死循环测试", step=step_bad, action_results=[], memory=mem_bad,
                        post_action_frame=_mk_fr(step_bad), history_path="history.txt",
                    )
                assert bad_http_hits[0] == MAX_BLOCK_DISTILL_ATTEMPTS, f"Expected retry cap {MAX_BLOCK_DISTILL_ATTEMPTS}, got {bad_http_hits[0]}"
                assert mem_bad._pf_fold_blocks[0].distilled is False
        finally:
            hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_mgr_bridge

    asyncio.run(_run_pagoda_fold_and_slow_distill_suite())

    # 22. Cross-platform context_max_tokens config, /v1/models strict matching, hot-switch reset, & 400 overflow airbag.
    async def _run_context_window_config_and_bugfix_suite() -> None:
        import tempfile
        import httpx
        from typing import Any, AsyncIterator
        from skydive_agent.agent.runtime import SkyDiveRuntime
        from skydive_agent.api.server import create_app
        from skydive_agent.audio.asr import MockASR
        from skydive_agent.config import AppConfig
        from skydive_agent.llm.client import LLMCallResult, UnifiedDualModeLLM

        class _NoopWriter:
            def send(self, kind: int, payload: bytes) -> bool:
                return True

            def send_json(self, kind: int, obj: Any) -> bool:
                return True

        with tempfile.TemporaryDirectory() as td_ctx:
            cfg = AppConfig()
            cfg.context.runs_dir = td_ctx
            cfg.context.persistent_desktop_memory = False
            cfg.context.restore_recent_memory = False
            cfg.agent.dry_run = True
            cfg.agent.auto_capture_screen = False
            cfg.llm.base_url = "http://127.0.0.1:18080/v1"
            cfg.llm.model = "my-256k-vlm"

            b_ctx = hb.HostBridge(upstream, _NoopWriter())  # type: ignore[arg-type]
            assert b_ctx.context_max_tokens == 131072
            b_ctx.app = create_app(cfg)
            b_ctx.rpc_client = httpx.AsyncClient(
                transport=httpx.ASGITransport(app=b_ctx.app),
                base_url="http://127.0.0.1:8790",
            )
            try:
                # 22a. Default export & POST /v1/config live update
                r_get = await b_ctx.rpc_client.get("/v1/config")
                assert r_get.status_code == 200
                exported = b_ctx.plugins.export_config(b_ctx)
                assert exported["context_max_tokens"] == 131072

                b_ctx._apply_playfast_config({"context_max_tokens": 262144})
                rt_ctx = b_ctx.app.state.runtime
                assert b_ctx.context_max_tokens == 262144
                assert rt_ctx.cfg.context.max_tokens == 262144
                assert rt_ctx.memory.effective_max_tokens == 262144
                assert rt_ctx.memory.input_budget == 262144 - 4096

                # 22b. Multi-model /v1/models strict ID matching (must NOT pick bge-reranker-8k's 8192)
                models_payload = {
                    "data": [
                        {"id": "bge-reranker-8k", "max_model_len": 8192},
                        {"id": "my-256k-vlm"},
                    ]
                }

                def _models_handler(req: httpx.Request) -> httpx.Response:
                    return httpx.Response(200, json=models_payload)

                async with httpx.AsyncClient(transport=httpx.MockTransport(_models_handler)) as mock_m:
                    llm_m = UnifiedDualModeLLM(cfg.llm, http_client=mock_m, session_id="s_ctx_22b")
                    assert await llm_m.detect_max_model_len() is None
                    assert rt_ctx.memory.set_server_max_model_len(None) == 262144

                    models_payload["data"][1]["max_model_len"] = 131072
                    assert await llm_m.detect_max_model_len() == 131072
                    assert rt_ctx.memory.set_server_max_model_len(131072) == 131072

                # 22c. Hot model switch resets cached server clamp (32K -> 200K cloud omitting max_model_len)
                srv_table: dict[str, int | None] = {
                    "local-32k-vlm": 32768,
                    "cloud-200k-vlm": None,
                }

                class _SwitchLLM:
                    def __init__(self, llm_cfg: Any) -> None:
                        self.cfg = llm_cfg
                        self.last_usage: dict[str, Any] = {}
                        self.last_ttft_ms: float | None = 5.0
                        self.detect_calls = 0

                    async def detect_max_model_len(self) -> int | None:
                        self.detect_calls += 1
                        return srv_table.get(self.cfg.model)

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        yield 'done "ok"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        return LLMCallResult(content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}')

                    async def aclose(self) -> None:
                        return None

                cfg_sw = AppConfig()
                cfg_sw.context.runs_dir = td_ctx
                cfg_sw.context.persistent_desktop_memory = False
                cfg_sw.context.restore_recent_memory = False
                cfg_sw.context.max_tokens = 204800
                cfg_sw.agent.dry_run = True
                cfg_sw.agent.auto_capture_screen = False
                cfg_sw.llm.base_url = "http://127.0.0.1:18081/v1"
                cfg_sw.llm.model = "local-32k-vlm"
                sw_llm = _SwitchLLM(cfg_sw.llm)
                rt_sw = SkyDiveRuntime(cfg_sw, llm=sw_llm, asr=MockASR())
                rt_sw.update_frame(b"fake-jpeg-bytes", 320, 180, label="init")

                res_sw1 = await rt_sw.submit_text("step 1", source="text", wait=True)
                assert res_sw1["status"] == "completed"
                assert rt_sw.memory.effective_max_tokens == 32768
                assert sw_llm.detect_calls == 1

                cfg_sw.llm.model = "cloud-200k-vlm"
                res_sw2 = await rt_sw.submit_text("step 2", source="text", wait=True)
                assert res_sw2["status"] == "completed"
                assert sw_llm.detect_calls == 2, f"Expected re-probe on model switch, got {sw_llm.detect_calls}"
                assert rt_sw.memory.effective_max_tokens == 204800, (
                    f"Hot switch stuck at old 32K clamp: {rt_sw.memory.effective_max_tokens}"
                )

                # 22d. HTTP 400 context-overflow auto-clamp airbag & retry (no spurious 'error' event emitted)
                class _OverflowOnceLLM:
                    def __init__(self, llm_cfg: Any) -> None:
                        self.cfg = llm_cfg
                        self.last_usage: dict[str, Any] = {}
                        self.last_ttft_ms: float | None = 5.0
                        self.attempts = 0

                    async def detect_max_model_len(self) -> int | None:
                        return None

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.attempts += 1
                        if self.attempts == 1:
                            raise RuntimeError(
                                "Fast action LLM HTTP 400: This model's maximum context length is 65536 tokens."
                            )
                        yield 'done "recovered"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        return LLMCallResult(content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}')

                    async def aclose(self) -> None:
                        return None

                cfg_ovf = AppConfig()
                cfg_ovf.context.runs_dir = td_ctx
                cfg_ovf.context.persistent_desktop_memory = False
                cfg_ovf.context.restore_recent_memory = False
                cfg_ovf.context.max_tokens = 204800
                cfg_ovf.agent.dry_run = True
                cfg_ovf.agent.auto_capture_screen = False
                cfg_ovf.llm.base_url = "http://127.0.0.1:18082/v1"
                cfg_ovf.llm.model = "hidden-64k-relay"
                ovf_llm = _OverflowOnceLLM(cfg_ovf.llm)
                emitted_events: list[str] = []

                async def _capture_ev(ev: Any) -> None:
                    emitted_events.append(str(getattr(ev, "type", ev)))

                rt_ovf = SkyDiveRuntime(cfg_ovf, llm=ovf_llm, asr=MockASR())
                rt_ovf.on_event(_capture_ev)
                rt_ovf.update_frame(b"fake-jpeg-bytes", 320, 180, label="init")
                # Seed an evictable earlier turn so the overflow airbag genuinely shrinks memory before retrying.
                rt_ovf.memory._turns.extend([
                    MemoryTurn(role="user", text="earlier task " + ("a" * 800), ts=1700000001.0),
                    MemoryTurn(role="assistant", text="noop", ts=1700000001.2),
                ])

                res_ovf = await rt_ovf.submit_text("recover after 400", source="text", wait=True)
                assert res_ovf["status"] == "completed", res_ovf
                assert ovf_llm.attempts == 2
                assert rt_ovf.memory.effective_max_tokens <= 65536, rt_ovf.memory.effective_max_tokens
                assert "error" not in emitted_events, f"Spurious error event emitted on auto-recovered overflow: {emitted_events}"
            finally:
                await b_ctx.rpc_client.aclose()

    asyncio.run(_run_context_window_config_and_bugfix_suite())

    # 23. Code-review regression suite (P0-1, P1-1, P1-3, P1-4, P1-5, P2-1, P2-2, P2-3)
    async def _run_code_review_regressions_suite() -> None:
        import io
        import tempfile
        import httpx
        from PIL import Image
        from typing import Any, AsyncIterator
        from plugins.action_guard import DesktopStateSnapshot
        from plugins.memory_compaction import (
            _collect_keep_drop_buckets,
            _compute_keep_recent_image_steps,
            compact_turn_snippet_high_snr,
            strip_deimaged_user_boilerplate,
        )
        from plugins.runtime_guards import (
            _is_context_overflow_error,
            _shrink_memory_on_context_overflow,
            normalize_malformed_dsml_line,
        )
        from skydive_agent.actions.parser import LineActionParser
        from skydive_agent.agent.runtime import SkyDiveRuntime
        from skydive_agent.api.server import create_app
        from skydive_agent.audio.asr import MockASR
        from skydive_agent.config import AppConfig, ContextConfig
        from skydive_agent.context.memory import MemoryTurn, SharedKVCacheMemory32K
        from skydive_agent.llm.client import LLMCallResult
        from skydive_agent.types import ActionCommand, ActionResult, ScreenFrame

        def _jpeg_bytes(bg: tuple[int, int, int], patch: tuple[int, int, int, int, tuple[int, int, int]] | None = None) -> bytes:
            im = Image.new("RGB", (320, 180), bg)
            if patch is not None:
                x0, y0, x1, y1, color = patch
                for xx in range(x0, x1):
                    for yy in range(y0, y1):
                        im.putpixel((xx, yy), color)
            buf = io.BytesIO()
            im.save(buf, format="JPEG", quality=85)
            return buf.getvalue()

        def _mk_frame_bytes(raw: bytes, seq_no: int) -> ScreenFrame:
            return ScreenFrame(
                jpeg_bytes=raw,
                width=320,
                height=180,
                seq=seq_no,
                ts=1700001000.0 + seq_no,
                display_bounds=(0, 0, 1920, 1080),
                display_id="1",
            )

        class _CaptureWriter:
            def __init__(self) -> None:
                self.msgs: list[tuple[int, dict[str, Any]]] = []

            def send(self, kind: int, payload: bytes) -> bool:
                return True

            def send_json(self, kind: int, obj: Any) -> bool:
                self.msgs.append((kind, obj))
                return True

        with tempfile.TemporaryDirectory(prefix="pf_review_reg_") as td_reg:
            # 23a-1 (P0-1): Mid-task HTTP 400 on Step 2 fast stream MUST NOT replay Step 1's GUI click.
            clicks_23a1 = [0]
            events_23a1: list[str] = []

            class _ClickExec23a:
                def __init__(self, counter: list[int]) -> None:
                    self._counter = counter

                async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> ActionResult:
                    if cmd.verb == "click":
                        self._counter[0] += 1
                    return ActionResult(command=cmd, ok=True, elapsed_ms=1.0)

            class _Step2FastOverflowLLM:
                def __init__(self, llm_cfg: Any) -> None:
                    self.cfg = llm_cfg
                    self.last_usage: dict[str, Any] = {}
                    self.last_ttft_ms: float | None = 3.0
                    self.step2_attempts = 0
                    self.fast_calls = 0

                async def detect_max_model_len(self) -> int | None:
                    return None

                async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                    self.fast_calls += 1
                    if self.fast_calls == 1:
                        yield "click 400 300\n"
                        return
                    self.step2_attempts += 1
                    if self.step2_attempts == 1:
                        raise RuntimeError(
                            "Fast action LLM HTTP 400: This model's maximum context length is 65536 tokens."
                        )
                    yield 'done "ok"\n'

                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    return LLMCallResult(content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}')

                async def aclose(self) -> None:
                    return None

            cfg_23a1 = AppConfig()
            cfg_23a1.context.runs_dir = td_reg
            cfg_23a1.context.persistent_desktop_memory = False
            cfg_23a1.context.restore_recent_memory = False
            cfg_23a1.context.max_tokens = 204800
            cfg_23a1.agent.dry_run = False
            cfg_23a1.agent.auto_capture_screen = False
            cfg_23a1.agent.fast_burst_max_steps = 4
            cfg_23a1.agent.post_action_settle_ms = 0
            cfg_23a1.agent.coord_space = "pixel"
            llm_23a1 = _Step2FastOverflowLLM(cfg_23a1.llm)
            rt_23a1 = SkyDiveRuntime(cfg_23a1, llm=llm_23a1, executor=_ClickExec23a(clicks_23a1), asr=MockASR())
            rt_23a1.on_event(lambda ev: _append_ev(events_23a1, ev))

            async def _append_ev(dst: list[str], ev: Any) -> None:
                dst.append(str(getattr(ev, "type", ev)))

            rt_23a1.update_frame(_jpeg_bytes((20, 20, 30)), 320, 180, label="init")
            res_23a1 = await rt_23a1.submit_text("click once then finish", source="text", wait=True)
            assert res_23a1["status"] == "completed", res_23a1
            assert clicks_23a1[0] == 1, f"Duplicate GUI click after Step-2 HTTP 400 overflow: {clicks_23a1[0]}"
            assert events_23a1.count("task.started") == 1, events_23a1
            assert "error" not in events_23a1, events_23a1
            assert llm_23a1.step2_attempts == 2

            # 23a-2 (P0-1 + P1-3): Slow-Brain Anthropic HTTP 400 overflow extracts 128000 (not 204512) and never replays click.
            clicks_23a2 = [0]
            events_23a2: list[str] = []
            is_ovf_ant, lim_ant = _is_context_overflow_error("prompt is too long: 204512 tokens > 128000 maximum")
            assert is_ovf_ant and lim_ant == 128000, (is_ovf_ant, lim_ant)

            class _SlowOverflowLLM:
                def __init__(self, llm_cfg: Any) -> None:
                    self.cfg = llm_cfg
                    self.last_usage: dict[str, Any] = {}
                    self.last_ttft_ms: float | None = 3.0
                    self.reflect_attempts = 0

                async def detect_max_model_len(self) -> int | None:
                    return None

                async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                    yield "click 400 300\n"

                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    self.reflect_attempts += 1
                    if self.reflect_attempts == 1:
                        raise RuntimeError(
                            "Reflection LLM HTTP 400: prompt is too long: 204512 tokens > 128000 maximum"
                        )
                    return LLMCallResult(content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}')

                async def aclose(self) -> None:
                    return None

            cfg_23a2 = AppConfig()
            cfg_23a2.context.runs_dir = td_reg
            cfg_23a2.context.persistent_desktop_memory = False
            cfg_23a2.context.restore_recent_memory = False
            cfg_23a2.context.max_tokens = 204800
            cfg_23a2.agent.dry_run = False
            cfg_23a2.agent.auto_capture_screen = False
            cfg_23a2.agent.fast_burst_max_steps = 1
            cfg_23a2.agent.post_action_settle_ms = 0
            cfg_23a2.agent.coord_space = "pixel"
            llm_23a2 = _SlowOverflowLLM(cfg_23a2.llm)
            rt_23a2 = SkyDiveRuntime(cfg_23a2, llm=llm_23a2, executor=_ClickExec23a(clicks_23a2), asr=MockASR())
            rt_23a2.on_event(lambda ev: _append_ev(events_23a2, ev))
            rt_23a2.update_frame(_jpeg_bytes((20, 20, 30)), 320, 180, label="init")
            res_23a2 = await rt_23a2.submit_text("click once then reflect", source="text", wait=True)
            assert res_23a2["status"] == "completed", res_23a2
            assert clicks_23a2[0] == 1, f"Duplicate GUI click after Slow HTTP 400 overflow: {clicks_23a2[0]}"
            assert events_23a2.count("task.started") == 1, events_23a2
            assert rt_23a2.memory.effective_max_tokens <= 128000, rt_23a2.memory.effective_max_tokens
            assert rt_23a2.memory.effective_max_tokens < 204800, rt_23a2.memory.effective_max_tokens
            assert llm_23a2.reflect_attempts == 2
            assert not any("interrupted by user" in str(getattr(t, "text", "")) for t in rt_23a2.memory._turns)

            # 23a-3 (P1-3): Under-counted local estimator MUST still shrink payload on HTTP 400 overflow.
            raw_img = _jpeg_bytes((40, 80, 120))
            mem_u = SharedKVCacheMemory32K(
                "System prompt.",
                ContextConfig(max_tokens=204800, reserve_output_tokens=4096, image_token_estimate=900),
            )
            for idx_u in range(10):
                mem_u.append_user(
                    f"Step {idx_u} user check " + ("x" * 120),
                    frame=_mk_frame_bytes(raw_img, idx_u + 1),
                    ts=1700001000.0 + idx_u,
                )
                mem_u.append_assistant(f"click {100 + idx_u} 200", ts=1700001000.5 + idx_u)
            st_u0 = mem_u.stats()
            assert st_u0["estimated_tokens"] < 30000, st_u0
            assert st_u0["attached_images"] == 10, st_u0
            did_shrink = _shrink_memory_on_context_overflow(mem_u, 65536)
            st_u1 = mem_u.stats()
            assert did_shrink is True
            assert st_u1["attached_images"] < st_u0["attached_images"], (st_u0, st_u1)
            assert st_u1["estimated_tokens"] < st_u0["estimated_tokens"], (st_u0, st_u1)

            # 23b (P1-1 + P2-3): Real POST /v1/config hot-switch resets stale 32K clamp & preserves ROI on same display_target.
            srv_23b: dict[str, int | None] = {
                "local-32k-vlm": 32768,
                "cloud-200k-vlm": None,
            }
            cfg_23b = AppConfig()
            cfg_23b.context.runs_dir = td_reg
            cfg_23b.context.persistent_desktop_memory = False
            cfg_23b.context.restore_recent_memory = False
            cfg_23b.context.max_tokens = 204800
            cfg_23b.agent.dry_run = True
            cfg_23b.agent.auto_capture_screen = False
            cfg_23b.llm.base_url = "http://127.0.0.1:18083/v1"
            cfg_23b.llm.model = "local-32k-vlm"
            w_23b = _CaptureWriter()
            b_23b = hb.HostBridge(upstream, w_23b)  # type: ignore[arg-type]
            b_23b.app = create_app(cfg_23b)
            b_23b._applied_display_target = b_23b.effective_display_target()
            b_23b.rpc_client = httpx.AsyncClient(
                transport=httpx.ASGITransport(app=b_23b.app),
                base_url="http://127.0.0.1:8790",
            )
            try:
                rt_23b = b_23b.app.state.runtime
                detect_hits_23b = [0]

                class _RpcSwitchLLM:
                    def __init__(self, llm_cfg: Any) -> None:
                        self.cfg = llm_cfg
                        self.last_usage: dict[str, Any] = {}
                        self.last_ttft_ms: float | None = 3.0

                    async def detect_max_model_len(self) -> int | None:
                        detect_hits_23b[0] += 1
                        return srv_23b.get(self.cfg.model)

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        yield 'done "ok"\n'

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        return LLMCallResult(content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}')

                    async def aclose(self) -> None:
                        return None

                rt_23b.llm = _RpcSwitchLLM(rt_23b.cfg.llm)
                rt_23b.update_frame(raw_img, 320, 180, label="init")
                await rt_23b.submit_text("probe 32k", source="text", wait=True)
                assert rt_23b.memory.effective_max_tokens == 32768
                assert rt_23b._server_len_checked is True
                assert detect_hits_23b[0] == 1

                # Seed active ROI & recent frame cache; changing context_max_tokens alone must preserve both.
                b_23b.active_roi = (100, 100, 500, 400)
                b_23b.active_roi_display_target = "1"
                b_23b._recent_frames.append(_mk_frame_bytes(raw_img, 99))

                rpc_sw_payload = json.dumps({
                    "id": 231,
                    "method": "POST",
                    "path": "/v1/config",
                    "body": {
                        "url": "http://127.0.0.1:18083/v1",
                        "model": "cloud-200k-vlm",
                        "display_target": "auto",
                        "playfast": {"context_max_tokens": 204800},
                    },
                }).encode("utf-8")
                await b_23b.handle_rpc(rpc_sw_payload)
                assert getattr(rt_23b.memory, "_pf_server_max_len", None) is None, "Stale 32K server len survived POST /v1/config"
                assert rt_23b._server_len_checked is False, "Stale _server_len_checked survived POST /v1/config"
                assert rt_23b.memory.effective_max_tokens == 204800, rt_23b.memory.effective_max_tokens
                assert b_23b.active_roi == (100, 100, 500, 400), "Unchanged display_target wiped active_roi"
                assert len(b_23b._recent_frames) == 1, "Unchanged display_target wiped _recent_frames"

                await rt_23b.submit_text("probe 200k", source="text", wait=True)
                assert detect_hits_23b[0] == 2
                assert rt_23b.memory.effective_max_tokens == 204800

                # Changing display_target MUST reset ROI and recent frame cache.
                rpc_disp_payload = json.dumps({
                    "id": 232,
                    "method": "POST",
                    "path": "/v1/config",
                    "body": {"display_target": "2"},
                }).encode("utf-8")
                await b_23b.handle_rpc(rpc_disp_payload)
                assert b_23b.active_roi is None
                assert len(b_23b._recent_frames) == 0
            finally:
                await b_23b.rpc_client.aclose()

            # 23c (P1-4): `_ensure_exact_cursor` works under `input_proxy` and respects long-press user takeover.
            if sys.platform == "win32":
                import os_backend.windows as win_os_r
                import skydive_agent.actions.windows_executor as win_exec_r
                from plugins.win_desktop import create_playfast_windows_executor as make_pf_win_ex_r

                sim_os_cur: list[tuple[int, int]] = [(900, 500)]
                proxy_log: list[tuple[str, tuple[int, int], int]] = []
                drift_mode = ["hover"]

                class _SimServiceProxy:
                    updates_os_cursor = True

                    def send_inputs(self, batch: list[Any]) -> None:
                        for it in batch:
                            if int(it.type) == 0:
                                fl = int(it.u.mi.dwFlags)
                                if fl & 0x8000:
                                    nx = int(round(int(it.u.mi.dx) * 2559.0 / 65535.0))
                                    ny = int(round(int(it.u.mi.dy) * 1079.0 / 65535.0))
                                    sim_os_cur[0] = (nx, ny)
                                    proxy_log.append(("move", sim_os_cur[0], fl))
                                else:
                                    proxy_log.append(("btn", sim_os_cur[0], fl))

                def _fake_sleep_ms(ms: float) -> None:
                    if drift_mode[0] == "hover" and ms >= 15.0:
                        drift_mode[0] = "done"
                        sim_os_cur[0] = (908, 500)
                    elif drift_mode[0] == "takeover" and ms >= 200.0:
                        drift_mode[0] = "done"
                        sim_os_cur[0] = (1020, 500)

                orig_rc_r = win_os_r.read_os_cursor_pos
                orig_sl_r = win_os_r._hr_sleep_ms
                orig_ld_r = win_exec_r.list_windows_displays
                orig_vb_r = win_exec_r.get_windows_virtual_bounds
                win_os_r.read_os_cursor_pos = lambda: sim_os_cur[0]
                win_os_r._hr_sleep_ms = _fake_sleep_ms
                win_exec_r.list_windows_displays = lambda: [
                    {"id": 1, "device": r"\\.\DISPLAY1", "left": 0, "top": 0, "width": 2560, "height": 1080, "primary": True}
                ]
                win_exec_r.get_windows_virtual_bounds = lambda: (0, 0, 2560, 1080)
                try:
                    proxy_ex = make_pf_win_ex_r(input_proxy=_SimServiceProxy(), display_target="1", click_hover_ms=30, click_hold_ms=0)
                    fr_r = ScreenFrame(
                        jpeg_bytes=b"x", width=2560, height=1080, seq=1,
                        display_bounds=(0, 0, 2560, 1080), display_id="1",
                    )
                    # First in-place click (dist=0) with 8px hover drift MUST snap back under input_proxy.
                    cmd_clk_r = parse_action_line("click 900 500")
                    assert cmd_clk_r is not None
                    assert (await proxy_ex.execute(cmd_clk_r, fr_r)).ok
                    downs_r = [e for e in proxy_log if e[0] == "btn" and (e[2] & 0x0002) != 0]
                    assert len(downs_r) == 1 and downs_r[0][1] == (900, 500), f"Proxy drift snap failed: {proxy_log}"

                    # Long press where user physically moves mouse 120px away MUST release in-place (no yank-back).
                    proxy_log.clear()
                    drift_mode[0] = "takeover"
                    cmd_lp_r = ActionCommand(verb="long_press", args={"x": 900, "y": 500, "ms": 350}, raw="long_press 900 500 350")
                    assert (await proxy_ex.execute(cmd_lp_r, fr_r)).ok
                    ups_r = [e for e in proxy_log if e[0] == "btn" and (e[2] & 0x0004) != 0]
                    assert len(ups_r) == 1 and ups_r[0][1] == (1020, 500), f"Long-press yanked user cursor back: {proxy_log}"
                finally:
                    win_os_r.read_os_cursor_pos = orig_rc_r
                    win_os_r._hr_sleep_ms = orig_sl_r
                    win_exec_r.list_windows_displays = orig_ld_r
                    win_exec_r.get_windows_virtual_bounds = orig_vb_r

            # 23d (P1-5): Dynamic background dead-spot click MUST preserve upstream loop warning.
            class _DynOSStub:
                def __init__(self, d_dir: Path) -> None:
                    self.snap = DesktopStateSnapshot(window_title="VideoPlayer", focus_id=7, cursor_busy=False)
                    self.data_dir = d_dir

                def query_desktop_state(self) -> DesktopStateSnapshot:
                    return self.snap

                def is_cursor_busy(self) -> bool:
                    return False

                def has_held_inputs(self, executor: Any) -> bool:
                    return False

                def release_held_inputs(self, executor: Any) -> int:
                    return 0

                def get_playfast_data_dir(self) -> Path:
                    return self.data_dir

            prev_ab_23d = hb.DEFAULT_PLUGIN_MANAGER.active_bridge
            hb.DEFAULT_PLUGIN_MANAGER.active_bridge = type(
                "_DynBridge",
                (),
                {
                    "os_backend": _DynOSStub(Path(td_reg)),
                    "no_effect_max_streak": 3,
                    "adaptive_settle_enabled": False,
                    "desktop_perception_enabled": False,
                    "playbook_enabled": False,
                    "goal_text": "",
                    "goal_state": "",
                    "executor": object(),
                    "session": None,
                },
            )()
            try:
                dyn_frames = [
                    _jpeg_bytes((20, 20, 20), (200, 0, 320, 120, (230, 50, 50))),
                    _jpeg_bytes((20, 20, 20), (200, 0, 320, 120, (50, 230, 50))),
                    _jpeg_bytes((20, 20, 20), (200, 0, 320, 120, (50, 80, 240))),
                ]
                dyn_idx = [0]
                reflect_dyn: list[str] = []

                class _DynExec:
                    async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> ActionResult:
                        dyn_idx[0] += 1
                        return ActionResult(command=cmd, ok=True, elapsed_ms=1.0)

                class _DynSeqLLM:
                    def __init__(self) -> None:
                        self.i = 0
                        self.last_usage: dict[str, Any] = {}
                        self.last_ttft_ms: float | None = 2.0

                    async def stream_fast_action(self, messages: list[dict[str, Any]]) -> AsyncIterator[str]:
                        self.i += 1
                        yield ("click 80 60\n" if self.i <= 2 else 'done "ok"\n')

                    async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                        reflect_dyn.append(str(messages[-1].get("content")))
                        return LLMCallResult(content='{"task_completed": true, "should_continue": false, "next_action_plan": ""}')

                    async def aclose(self) -> None:
                        return None

                cfg_23d = AppConfig()
                cfg_23d.context.runs_dir = td_reg
                cfg_23d.context.persistent_desktop_memory = False
                cfg_23d.context.restore_recent_memory = False
                cfg_23d.agent.dry_run = False
                cfg_23d.agent.auto_capture_screen = False
                cfg_23d.agent.fast_burst_max_steps = 10
                cfg_23d.agent.post_action_settle_ms = 0
                cfg_23d.agent.coord_space = "pixel"
                rt_23d = SkyDiveRuntime(
                    cfg_23d,
                    llm=_DynSeqLLM(),
                    executor=_DynExec(),
                    asr=MockASR(),
                    frame_provider=lambda seq: _mk_frame_bytes(dyn_frames[dyn_idx[0] % len(dyn_frames)], seq),
                )
                rt_23d.update_frame(dyn_frames[0], 320, 180, label="init")
                await rt_23d.submit_text("dead click on video background", wait=True)
                assert reflect_dyn, "Expected cycle_len=1 reflection on dead click"
                assert "Abandon this failing sequence" in reflect_dyn[0], reflect_dyn[0]
            finally:
                hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_ab_23d

            # 23e-1 (P2-1): Goal guidance P0 tagging, 600-char user cap, 16K image cap, and bash footer guard.
            long_tail_rule = "TAIL_CONSTRAINT_NEVER_DROP"
            long_req = "Immediate User Instruction: " + ("请按顺序检查每个窗口并核验配置参数。" * 15) + long_tail_rule
            assert len(long_req) > 300
            goal_prompt_turn = MemoryTurn(
                role="user",
                text=(
                    "[MODE: FAST_ACTION]\n"
                    "User Guidance / Preferences:\n"
                    "- 先选电信一区\n"
                    "- 遇到更新点稍后\n"
                    f"{long_req}\n"
                    "Step: 1/160\n"
                    "Inspect the latest screenshot and stream updates."
                ),
                frame=None,
                ts=1700001010.0,
            )
            snip_23e = compact_turn_snippet_high_snr(goal_prompt_turn)
            assert long_tail_rule in snip_23e, snip_23e
            p0_u, _, _, _ = _collect_keep_drop_buckets([snip_23e])
            assert any("先选电信一区" in c and "遇到更新点稍后" in c for c in p0_u), p0_u

            mem_16k = SharedKVCacheMemory32K(
                "Sys prompt " * 180,
                ContextConfig(
                    max_tokens=16384,
                    reserve_output_tokens=4096,
                    image_token_estimate=900,
                    keep_initial_frame=True,
                ),
            )
            keep_16k = _compute_keep_recent_image_steps(mem_16k)
            assert keep_16k <= 4, f"Expected 16K keep_recent_image_steps <= 4, got {keep_16k}"

            bash_text = (
                "[MODE: LOW_THINK_REFLECT]\n"
                "[BASH TOOL RESULT]\n"
                "stdout:\n"
                "line1\n"
                "Return strict JSON sample inside logged source code\n"
                "CRITICAL_STDOUT_AFTER_JSON_LINE\n"
                "line4\n"
                "line5\n"
                "line6\n"
                "line7\n"
                "line8\n"
                "Return strict JSON with exact keys: task_completed, should_continue, next_action_plan."
            )
            cleaned_bash = strip_deimaged_user_boilerplate(bash_text)
            assert "CRITICAL_STDOUT_AFTER_JSON_LINE" in cleaned_bash, cleaned_bash

            # 23e-2 (P2-2): Preserve `>` in malformed `paste <div>hello</div>` & ignore DSML inside unclosed `<parameter>`.
            assert (
                normalize_malformed_dsml_line('<｜｜DSML｜｜ invoke name="paste <div>hello</div></｜｜DSML｜｜ parameter>')
                == "paste <div>hello</div>"
            )
            lp = LineActionParser()
            emitted_p = []
            for ln in (
                '<｜DSML｜ invoke name="paste">\n',
                '<｜DSML｜ parameter name="text">\n',
                '<｜DSML｜ invoke name="click 10 20>\n',
                '</｜DSML｜ parameter>\n',
                '</｜DSML｜ invoke>\n',
            ):
                emitted_p.extend(lp.feed(ln))
            emitted_p.extend(lp.flush())
            assert not any(c.verb == "click" for c in emitted_p), f"Spurious click parsed from parameter body: {emitted_p}"
            assert any(c.verb == "paste" and "click 10 20" in str(c.args.get("text", "")) for c in emitted_p), emitted_p

    asyncio.run(_run_code_review_regressions_suite())

    # 24. Second-round holistic review regressions (P0-1, P1-1..P1-7, P2-1..P2-3, P3-3).
    async def _run_second_review_regressions_suite() -> None:
        from plugins.desktop_shortcuts import _unquote_arg
        from plugins.dual_brain import DualBrainPlugin, DualBrainRouterLLM
        from plugins.llm_dialect import classify_recoverable_400, resolve_wire_endpoint
        from plugins.memory_compaction import (
            FoldBlock,
            _maybe_distill_memory_after_reflect,
            _summarize_user_turn_body_ex,
        )
        from plugins.runtime_guards import (
            _ContextOverflowGuardLLMProxy,
            _is_context_overflow_error,
            _shrink_memory_on_context_overflow,
            normalize_malformed_dsml_line,
            unwrap_llm_proxy,
        )
        from skydive_agent.actions.parser import LineActionParser, parse_action_line
        from skydive_agent.agent.runtime import SkyDiveRuntime
        from skydive_agent.config import AppConfig, ContextConfig, LLMConfig
        from skydive_agent.context.memory import MemoryTurn, SharedKVCacheMemory32K
        from skydive_agent.llm.client import LLMCallResult, UnifiedDualModeLLM
        from skydive_agent.types import ActionCommand, ActionResult as _AR24Base, ScreenFrame

        class _DummyExec:
            async def execute(self, cmd: ActionCommand, frame: ScreenFrame | None = None) -> _AR24Base:
                return _AR24Base(command=cmd, ok=True, elapsed_ms=0.5)

        # 24a (P0-1 + P1-2): Mid-task config update never nests proxy, wipes prev_slow secret,
        # propagates _dedup_enabled=False, resets _pf_adaptive_state, and runs dual_brain before runtime_guards.
        with tempfile.TemporaryDirectory(prefix="pf_r2_24a_") as td_24a:
            cfg_24a = AppConfig()
            cfg_24a.context.runs_dir = td_24a
            cfg_24a.context.persistent_desktop_memory = False
            cfg_24a.context.restore_recent_memory = False
            cfg_24a.context.max_tokens = 131072
            cfg_24a.llm.base_url = "http://127.0.0.1:18090/v1"
            cfg_24a.llm.model = "fast-m"
            cfg_24a.llm.api_key_value = "sk-fast"
            cfg_24a.agent.auto_capture_screen = False
            cfg_24a.agent.dry_run = True
            rt_24a = SkyDiveRuntime(cfg_24a, executor=_DummyExec())
            rt_24a.llm = UnifiedDualModeLLM(cfg_24a.llm)
            rt_24a.llm._dedup_enabled = True
            rt_24a.llm._pf_adaptive_state = {
                "forced_min_effort": "low",
                "stripped_params": {"thinking"},
                "force_max_completion_tokens": True,
            }
            old_slow_cfg = LLMConfig(
                dialect="deepseek",
                base_url="http://127.0.0.1:18091/v1",
                model="slow-16k",
                api_key_value="sk-secret-old-slow",
            )
            old_slow = UnifiedDualModeLLM(old_slow_cfg)
            router_old = DualBrainRouterLLM(rt_24a.llm, slow_llm=old_slow, slow_enabled=True)
            rt_24a.llm = router_old
            rt_24a.reflector.llm = router_old

            guard_wrap = _ContextOverflowGuardLLMProxy(router_old, rt_24a)
            rt_24a.llm = guard_wrap
            rt_24a.reflector.llm = guard_wrap
            guard_wrap._dedup_enabled = False
            assert router_old._dedup_enabled is False, "Proxy __setattr__ must forward _dedup_enabled"

            # Record old slow 16K clamp and seed >16K tokens in memory
            rt_24a.memory.set_server_max_model_len(16384)
            for idx_t in range(6):
                rt_24a.memory._turns.append(MemoryTurn(role="user", text="A" * 16000, ts=1700000000.0 + idx_t))
                rt_24a.memory._turns.append(MemoryTurn(role="assistant", text="ok", ts=1700000000.5 + idx_t))
            turns_before_swap = len(rt_24a.memory._turns)

            bridge_24a = type(
                "_B24a",
                (),
                {
                    "app": None,
                    "session": type("_S24a", (), {"runtime": rt_24a})(),
                    "fast_reasoning_effort": "disabled",
                    "fast_llm_protocol": "deepseek",
                    "fast_thinking_format": "auto",
                    "slow_reasoning_effort": "low",
                    "slow_llm_enabled": True,
                    "slow_llm_url": "http://127.0.0.1:18092/v1",
                    "slow_llm_model": "slow-128k",
                    "slow_llm_dialect": "deepseek",
                    "slow_llm_protocol": "deepseek",
                    "slow_thinking_format": "auto",
                    "_slow_llm_api_key": "sk-secret-new-slow",
                    "slow_llm_key_inherited": False,
                    "context_max_tokens": 131072,
                    "max_steps_per_task": 160,
                },
            )()
            hb.DEFAULT_PLUGIN_MANAGER.apply_config(
                bridge_24a,
                {
                    "context_max_tokens": 131072,
                    "slow_llm": {
                        "enabled": True,
                        "base_url": "http://127.0.0.1:18092/v1",
                        "model": "slow-128k",
                        "api_key": "sk-secret-new-slow",
                    },
                },
            )
            assert old_slow.cfg.api_key_value == "", "Old slow_llm API key MUST be wiped on mid-task swap!"
            assert len(rt_24a.memory._turns) == turns_before_swap, (
                f"Switching slow brain 16K->128K must not evict memory using stale 16K clamp: "
                f"{turns_before_swap} -> {len(rt_24a.memory._turns)}"
            )
            assert unwrap_llm_proxy(rt_24a.llm) is router_old
            assert not isinstance(object.__getattribute__(guard_wrap, "_inner"), _ContextOverflowGuardLLMProxy)
            assert router_old.slow_llm.cfg.model == "slow-128k"

            # Adaptive state must reset when fast model changes
            router_old.fast_llm._pf_slot_adaptive_sig = ("http://127.0.0.1:18090/v1", "old-fast", "deepseek", "auto")
            hb.DEFAULT_PLUGIN_MANAGER.apply_config(bridge_24a, {})
            assert router_old.fast_llm._pf_adaptive_state["stripped_params"] == set()
            assert router_old.fast_llm._pf_adaptive_state["forced_min_effort"] == ""

        # 24b (P1-1 + P2-2): Overflow regex accuracy, Gemini/SGLang markers, classify_recoverable_400 guard,
        # 1-turn no-replay return False, 3-turn [U1, A1, U2] fold, and explicit endpoint suffix without /v1.
        assert _is_context_overflow_error(
            '{"code":"max_seq_len_exceeded","param":"max_tokens","message":"max_tokens (4096) + prompt (126000) > 128000"}'
        ) == (True, 128000)
        assert _is_context_overflow_error(
            "The input token count (1105432) exceeds the maximum number of tokens allowed (1048576)"
        ) == (True, 1048576)
        assert _is_context_overflow_error(
            "Prompt is longer than the model's context length (32768 tokens)."
        ) == (True, 32768)
        assert _is_context_overflow_error(
            "decoder prompt (length 35000) is longer than the maximum model length of 32768"
        ) == (True, 32768)
        assert _is_context_overflow_error(
            "input length and max_tokens exceed context limit: 198000 + 8192 > 200000"
        ) == (True, 200000)
        assert (
            classify_recoverable_400(
                400,
                '{"type":"invalid_request_error","message":"input length and thinking budget_tokens exceed context limit: 198000 + 8192 > 200000"}',
                {"thinking": {"type": "enabled"}},
            )
            is None
        )
        assert resolve_wire_endpoint("http://127.0.0.1:8080/chat/completions", "openai_completions") == (
            "http://127.0.0.1:8080/chat/completions"
        )

        # Single unshrinkable turn must return False (no 6x replay loop) & clamp floor >= 16384.
        cfg_1t = ContextConfig()
        cfg_1t.max_tokens = 131072
        mem_1t = SharedKVCacheMemory32K("Sys.", cfg_1t)
        mem_1t._turns.append(MemoryTurn(role="user", text="hello", ts=1.0))
        assert _shrink_memory_on_context_overflow(mem_1t, 4096) is False
        assert int(mem_1t._pf_overflow_max_tokens) >= 16384

        # 3-turn [U1, A1, U2] low-estimate overflow must fold (U1, A1) into compaction summary.
        cfg_3t = ContextConfig()
        cfg_3t.max_tokens = 131072
        mem_3t = SharedKVCacheMemory32K("Sys.", cfg_3t)
        mem_3t._turns.extend([
            MemoryTurn(role="user", text="step one " + ("x" * 1200), ts=1.0),
            MemoryTurn(role="assistant", text="click 100 100", ts=1.2),
            MemoryTurn(role="user", text="current step two " + ("y" * 800), ts=2.0),
        ])
        assert _shrink_memory_on_context_overflow(mem_3t, 32768) is True
        assert any(getattr(t, "tag", "") == "compaction_summary_user" for t in mem_3t._turns)
        assert "current step two" in mem_3t._turns[-1].text

        # 24c (P1-3 + P2-1): Zombie FoldBlock liveness check during async distill + P0 `" | "` & Overall Goal.
        req_body, has_req = _summarize_user_turn_body_ex(
            "Overall Goal: 整理下载目录\n禁止移动压缩包\n对比 A | B 方案，严禁删除 B"
        )
        assert has_req is True
        assert "禁止移动压缩包" in req_body and "严禁删除 B" in req_body and "A ｜ B" in req_body

        zombie_cfg = ContextConfig()
        zombie_cfg.max_tokens = 131072
        mem_z = SharedKVCacheMemory32K("Sys.", zombie_cfg)
        blk_z = FoldBlock(
            block_id=1, tier=1, ts_start="10:00:00.000", ts_end="10:01:00.000",
            seq_start=1, seq_end=8, turn_count=8,
            summary="- [User] old task", raw_snippets=["- [10:00:00.000] (user): old task"],
        )
        mem_z._pf_fold_blocks = [blk_z]
        mem_z._turns.extend(mem_z._build_compaction_pair())
        epoch_before_z = mem_z._prefix_epoch

        class _MutatingDistillSlow:
            async def distill_fold_block(self, messages: list[dict[str, Any]], *, goal: str = "") -> dict[str, str]:
                # Simulate concurrent pagoda promotion replacing blk_z with a merged Tier-2 block.
                mem_z._pf_fold_blocks[:] = [
                    FoldBlock(
                        block_id=2, tier=2, ts_start="10:00:00.000", ts_end="10:02:00.000",
                        seq_start=1, seq_end=16, turn_count=16,
                        summary="- [User] merged tier2", raw_snippets=["- [10:00:00.000] (user): merged tier2"],
                        distilled=True,
                    )
                ]
                return {"summary": "stale zombie summary"}

        ref_z = type("_RefZ", (), {"llm": _MutatingDistillSlow()})()
        from skydive_agent.context.memory import estimate_text_tokens as _est_tok_z

        await _maybe_distill_memory_after_reflect(ref_z, memory=mem_z, goal="g", estimate_tokens_fn=_est_tok_z)
        assert mem_z._pf_fold_blocks[0].block_id == 2 and "stale zombie" not in mem_z._pf_fold_blocks[0].summary
        assert mem_z._prefix_epoch == epoch_before_z, "Zombie FoldBlock must not bump _prefix_epoch!"

        # 24d (P1-4 + P1-5 + P1-6 + P1-7 + P2-3 + P3-3):
        # Raw Windows path unquoting before json.loads; middle_click alias; DSML merged-attr & HTML `</div>`.
        assert _unquote_arg(r'"C:\temp\new\report.txt"') == r"C:\temp\new\report.txt"
        assert _unquote_arg(r'"D:\tools\node\bin\npm.cmd"') == r"D:\tools\node\bin\npm.cmd"
        assert _unquote_arg(json.dumps(r"C:\temp\new\report.txt")) == r"C:\temp\new\report.txt"
        mc = parse_action_line("middle_click 120 240")
        assert mc is not None and mc.verb == "click" and mc.args.get("button") == "middle"
        assert (
            normalize_malformed_dsml_line('<｜DSML｜ invoke name="type" <div>hello</div>')
            == "type <div>hello</div>"
        )
        assert 'parameter name="text" string="true">line1' in normalize_malformed_dsml_line(
            '<｜｜DSML｜｜ invoke name="paste" string="true">line1'
        )
        lp2 = LineActionParser()
        ev2 = []
        for ln in (
            '<｜DSML｜ invoke name="paste">\n',
            '<｜DSML｜ parameter name="text">\n',
            '<｜DSML｜ invoke name="click" >\n',
            '</｜DSML｜ parameter>\n',
            '</｜DSML｜ invoke>\n',
        ):
            ev2.extend(lp2.feed(ln))
        ev2.extend(lp2.flush())
        assert not any(c.verb == "click" for c in ev2) and any(c.verb == "paste" for c in ev2)

        if sys.platform == "win32":
            import os_backend.windows as win_os_24
            import skydive_agent.actions.windows_executor as win_exec_24
            from plugins.win_desktop import create_playfast_windows_executor as make_pf_24

            cur_24 = [(100, 100)]
            log_24: list[tuple[str, tuple[int, int], int]] = []
            mode_24 = ["abort_md"]
            ex_ref_24: list[Any] = []

            class _SimProxy24:
                updates_os_cursor = True

                def send_inputs(self, batch: list[Any]) -> None:
                    for it in batch:
                        if int(it.type) == 0:
                            fl = int(it.u.mi.dwFlags)
                            if fl & 0x8000:
                                cur_24[0] = (
                                    int(round(int(it.u.mi.dx) * 2559.0 / 65535.0)),
                                    int(round(int(it.u.mi.dy) * 1079.0 / 65535.0)),
                                )
                                log_24.append(("move", cur_24[0], fl))
                            else:
                                log_24.append(("btn", cur_24[0], fl))

            def _sleep_24(ms: float) -> None:
                if mode_24[0] == "abort_md" and ms >= 16.0:
                    mode_24[0] = "done"
                    ex_ref_24[0].release_all_held_buttons()
                elif mode_24[0] == "glide_drift" and ms >= 15.0:
                    mode_24[0] = "done"
                    cur_24[0] = (1400, 700)
                elif mode_24[0] == "drag_takeover" and ms >= 40.0:
                    mode_24[0] = "done"
                    cur_24[0] = (1350, 500)

            o_rc = win_os_24.read_os_cursor_pos
            o_sl = win_os_24._hr_sleep_ms
            o_ld = win_exec_24.list_windows_displays
            o_vb = win_exec_24.get_windows_virtual_bounds
            win_os_24.read_os_cursor_pos = lambda: cur_24[0]
            win_os_24._hr_sleep_ms = _sleep_24
            win_exec_24.list_windows_displays = lambda: [
                {"id": 1, "device": r"\\.\DISPLAY1", "left": 0, "top": 0, "width": 2560, "height": 1080, "primary": True}
            ]
            win_exec_24.get_windows_virtual_bounds = lambda: (0, 0, 2560, 1080)
            try:
                ex_24 = make_pf_24(input_proxy=_SimProxy24(), display_target="1", click_hover_ms=26, click_hold_ms=0)
                ex_ref_24.append(ex_24)
                fr_24 = ScreenFrame(
                    jpeg_bytes=b"x", width=2560, height=1080, seq=1,
                    display_bounds=(0, 0, 2560, 1080), display_id="1",
                )
                # Abort during hover of mouse_down MUST NOT emit LEFTDOWN or leave held button.
                await ex_24.execute(ActionCommand(verb="mouse_down", args={"x": 500, "y": 500}, raw="mouse_down 500 500"), fr_24)
                assert not [e for e in log_24 if e[0] == "btn" and (e[2] & 0x0002)], f"Aborted mouse_down pressed! {log_24}"
                assert ex_24.held_buttons_snapshot() == ()

                # Large >2.5px OS cursor drift during glide/hover MUST snap back accurately to (500, 500).
                log_24.clear()
                mode_24[0] = "glide_drift"
                await ex_24.execute(parse_action_line("click 500 500"), fr_24)
                downs_24 = [e for e in log_24 if e[0] == "btn" and (e[2] & 0x0002)]
                assert len(downs_24) == 1 and downs_24[0][1] == (500, 500), f"Large drift click missed target: {log_24}"

                # 2-point drag with >48px user takeover MUST release in-place at user's cursor (no yank to x2,y2).
                log_24.clear()
                mode_24[0] = "drag_takeover"
                await ex_24.execute(parse_action_line("drag 500 500 1000 500"), fr_24)
                ups_24 = [e for e in log_24 if e[0] == "btn" and (e[2] & 0x0004)]
                assert len(ups_24) == 1 and ups_24[0][1] == (1350, 500), f"2-point drag yanked user cursor back: {log_24}"
            finally:
                win_os_24.read_os_cursor_pos = o_rc
                win_os_24._hr_sleep_ms = o_sl
                win_exec_24.list_windows_displays = o_ld
                win_exec_24.get_windows_virtual_bounds = o_vb

        # ActionGuard: 1.2% distant animation keeps cycle_len=1 alarm (closes [0.35%, 2.0%) gap)
        # AND 1~2px jitter dead clicks over animated background trigger 3-strike local dead-click guard.
        from plugins.action_guard import get_runtime_guard_state
        from skydive_agent.agent.reflector import PostActionReflector

        with tempfile.TemporaryDirectory(prefix="pf_r2_ag_") as td_ag2:
            cfg_ag2 = AppConfig()
            cfg_ag2.context.runs_dir = td_ag2
            cfg_ag2.context.persistent_desktop_memory = False
            cfg_ag2.context.restore_recent_memory = False
            cfg_ag2.agent.auto_capture_screen = False
            cfg_ag2.agent.dry_run = False
            cfg_ag2.agent.fast_burst_max_steps = 12
            cfg_ag2.agent.post_action_settle_ms = 0
            cfg_ag2.agent.coord_space = "pixel"
            seq_ag2 = [1]
            toggle_ag2 = [0]

            def _make_anim_frame(s_no: int) -> ScreenFrame:
                toggle_ag2[0] ^= 1
                im = Image.new("RGB", (320, 180), color=(30, 34, 42))
                # Animate ~1.2% distant corner rectangle (x in 275..320, y in 0..16) far from click (80, 60).
                if toggle_ag2[0]:
                    im.paste((240, 220, 60), (275, 0, 320, 16))
                buf = io.BytesIO()
                im.save(buf, format="JPEG", quality=80)
                return ScreenFrame(
                    jpeg_bytes=buf.getvalue(), width=320, height=180, seq=s_no,
                    ts=time.time() + 0.002, display_bounds=(0, 0, 320, 180), display_id="1",
                )

            class _AnimLoopLLM:
                def __init__(self) -> None:
                    self.seen_prompts: list[str] = []
                    self.last_usage = {"prompt_tokens": 50, "completion_tokens": 8}
                    self.last_ttft_ms = 2.0

                async def reflect_low_thinking(self, messages: list[dict[str, Any]]) -> LLMCallResult:
                    self.seen_prompts.append(str(messages[-1].get("content", "")))
                    return LLMCallResult(content='{"task_completed": false, "should_continue": false, "next_action_plan": "stop"}')

            anim_llm = _AnimLoopLLM()
            rt_ag2 = SkyDiveRuntime(cfg_ag2, executor=_DummyExec(), frame_provider=_make_anim_frame, fresh_frame_provider=_make_anim_frame)
            st_ag2 = get_runtime_guard_state(rt_ag2, max_streak=3, adaptive_settle=False)
            st_ag2.last_step_had_effect = True
            st_ag2.last_step_os_changed = False
            st_ag2.last_step_local_ratio = 0.0
            st_ag2.last_step_global_ratio = 0.012
            st_ag2.last_step_was_dynamic = False
            await PostActionReflector(anim_llm).evaluate(
                goal="test", step=3, action_results=[], memory=rt_ag2.memory,
                post_action_frame=_make_anim_frame(3), history_path="h.txt",
                loop_note="WARNING: Fast executor entered a 1-step repeating loop (click:80,60). Abandon this failing sequence.",
            )
            assert "Abandon this failing sequence" in anim_llm.seen_prompts[-1], anim_llm.seen_prompts[-1]

            # Jittered dead-clicks with distant 1.2% animation -> 3-strike local_dead_click_streak fires.
            st_ag2.local_dead_click_streak = 0
            st_ag2.forced_reflect_reason = ""
            from plugins.desktop_perception import DesktopStateSnapshot as _DSS24
            fixed_snap = _DSS24(window_title="AnimApp", focus_id=1, has_text_caret=False)
            stub_ag_os = type(
                "_StubAgOS24",
                (),
                {
                    "query_desktop_state": lambda self: fixed_snap,
                    "is_cursor_busy": lambda self: False,
                    "has_held_inputs": lambda self, _ex: False,
                    "release_held_inputs": lambda self, _ex: 0,
                },
            )()
            prev_ab_24 = hb.DEFAULT_PLUGIN_MANAGER.active_bridge
            hb.DEFAULT_PLUGIN_MANAGER.active_bridge = type("_StubAb24", (), {"os_backend": stub_ag_os})()
            try:
                for k in range(3):
                    pre_f = _make_anim_frame(10 + k * 2)
                    rt_ag2._store_captured_frame(pre_f, f"pre_{k}")
                    cmd_k = ActionCommand(verb="click", args={"x": 80 + k, "y": 60}, raw=f"click {80 + k} 60")
                    st_ag2.step_baseline_taken = True
                    st_ag2.pre_frame = pre_f
                    st_ag2.pre_os_snap = fixed_snap
                    st_ag2.was_dynamic_scene = False
                    st_ag2.pending_cmds = [cmd_k]
                    st_ag2.pending_all_ok = True
                    await rt_ag2._capture_post_action_frame(f"after_step_{k + 1}", fresh_after=0.0)
            finally:
                hb.DEFAULT_PLUGIN_MANAGER.active_bridge = prev_ab_24
            assert "[3-Strike No-Effect Guard]" in st_ag2.forced_reflect_reason, (
                f"Expected 3-strike local dead-click guard over 1.2% ambient animation, got: {st_ag2.forced_reflect_reason!r}"
            )

    asyncio.run(_run_second_review_regressions_suite())

    print("test_host_bridge: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
