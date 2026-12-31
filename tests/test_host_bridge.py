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

            if cmd.verb in ("click", "double_click", "right_click", "move"):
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

                # Also verify manual `zoom` -> `zoom_out` command handling.
                await b_inst._handle_commands([{"cmd_id": "z1", "line": "zoom 640 270", "target": {"x": 640, "y": 270}}])
                assert b_inst.active_roi is not None
                await b_inst._handle_commands([{"cmd_id": "z2", "line": "zoom_out"}])
                assert b_inst.active_roi is None
            finally:
                await b_inst.ws.close()
                await asyncio.gather(sess_task, return_exceptions=True)

    try:
        asyncio.run(_run_roi_closed_loop_test())
    finally:
        win_exec_mod.capture_windows_image = orig_cap_img
        win_exec_mod.resolve_windows_display = orig_res_disp

    print("test_host_bridge: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
