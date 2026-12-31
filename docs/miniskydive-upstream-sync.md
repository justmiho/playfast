# 上游 MiniSkydive 同步细则（SOP）

本文件记录将 Git 子模块 `third_party/miniskydive`（`https://github.com/MiG-NJU/MiniSkydive.git`）升级到上游新提交时的标准审计、适配与验证流程。

> 原则：**禁止直接修改 `third_party/miniskydive` 子模块源码**。所有 Playfast 专属集成、协议适配与扩展统一维护在 `integrations/miniskydive/host_bridge.py` 与 `agent/` 中。

---

## Step 1：拉取并审计变更范围

```powershell
git -C third_party/miniskydive fetch origin
git -C third_party/miniskydive log --oneline HEAD..origin/main
git -C third_party/miniskydive diff --stat HEAD..origin/main
```

重点审查以下文件：
- `src/skydive_agent/api/server.py`、`src/skydive_agent/config.py`（`/v1/config` 与配置项增删）
- `src/skydive_agent/api/skydive_session.py`、`src/skydive_agent/api/console_ui.py`（WebSocket 事件、`computer.commands`、`computer.label.updated` 状态语义）
- `src/skydive_agent/actions/windows_executor.py`（`SendInput`、UIPI 检查、`display_mismatch` 校验）
- `src/skydive_agent/actions/parser.py`（动作语法与 DSML 解析）
- `src/skydive_agent/agent/prompts.py`、`runtime.py`、`memory.py`（提示词模板、标注与上下文记忆）
- `windows/miniskydive_win.py`（官方 Windows 宿主参考实现）
- `pyproject.toml`（Python 依赖增减）

---

## Step 2：核对控制端 UI 壳

检查 `app/AgentController.*`、`app/AgentSettings.*`、`app/AgentSettingsPanel.qml`、`app/AgentFloatingWindow.qml`、`app/AgentOverlayWindow.qml`、`app/AgentHistoryWindow.qml`：
- 若上游 `/v1/config` 新增了用户可配字段，同步到 `AgentSettings` 与 `AgentSettingsPanel.qml`。
- 若上游 WebSocket 新增事件或调整 `computer.label.updated` / `task.updated` / `ink.draw` 语义，同步更新 `AgentController.cpp`（注意 `busy()` 须同时判定 `m_statusLabel` 与 `m_statusDetail`）。

---

## Step 3：核对被控端桥接层（`integrations/miniskydive/host_bridge.py`）

- 对照 `windows/miniskydive_win.py` 的改动，同步帧序号映射（`_recent_frames` / `frame_seq`）、`stale_frame` / `display_mismatch` 处理与新事件转发。
- 确认 `_HostProxiedWindowsExecutor`（`--host-input-proxy`）与上游 `WindowsExecutor._send_inputs` / `check_windows_uipi_target` 签名保持兼容。
- 确认 `--voice-pack` 对 `sys.path`、`os.add_dll_directory` 与 `cfg.asr.local_model_dir` 的挂载依然生效。

---

## Step 4：核对 Playfast 专属局部放大扩展（`zoom` / `zoom_out` 1:1 ROI）

目前局部放大由 `integrations/miniskydive/host_bridge.py` 的 `_install_upstream_roi_hooks()` 在内存中非侵入式挂载。每次升级上游时必须核对：

1. **检查上游是否已原生支持 `zoom` / `zoom_out`（或类似局部放大能力）**：
   - **若上游尚未实现**：保留 `_install_upstream_roi_hooks()`，并逐一核对以下 6 处兼容锚点未因上游重构失效：
     1. `skydive_agent.agent.prompts._SYSTEM_PROMPT_TEMPLATE` 的插入锚点字符串；
     2. `skydive_agent.actions.parser.parse_action_line` 与 `_dsml_block_to_line`；
     3. `skydive_agent.api.skydive_session.translate_command_to_skydive` 与 `_SkydiveWireExecutor.execute`；
     4. `skydive_agent.agent.runtime.SkyDiveRuntime._annotate_pointer_marker`；
     5. `skydive_agent.memory.SharedKVCacheMemory32K.append_user` / `messages_with_ephemeral_user`；
     6. `windows_executor.py` 对 `frame.display_bounds` 的 `display_mismatch` 边界校验不会误拒 ROI 裁剪框。
   - **若上游未来已原生实现局部放大**：评估直接切换使用上游原生实现，并从 `host_bridge.py` 中下线冗余的 `_install_upstream_roi_hooks()` 与对应兼容层（同步清理 `tests/test_host_bridge.py` 中的 hook 专用断言）。

---

## Step 5：切换子模块指针并核对打包裁剪规则

```powershell
git -C third_party/miniskydive checkout <target_commit>
```

- 若上游 `pyproject.toml` 新增了第三方依赖，同步检查 `packaging/windows/release_windows.ps1` 的依赖安装列表与 1 档无侵入裁剪规则（确保不误删新引入的运行库，且 `sherpa_onnx` 仍归属 `voice-pack`）。

---

## Step 6：全量回归验证（缺一不可）

```powershell
# 1. C++ 构建与核心/UI/安装器/服务测试
cmd /c '"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat" -arch=x64 -no_logo && cmake --build build\verify-ai --target playfast playfast_ui playfast_host playfast_service playfast_service_worker playfast_installer playfast_uninstaller playfast_packer agent_tunnel_test installer_test uninstaller_test && ctest --test-dir build\verify-ai --output-on-failure -R "home_page_test|agent_tunnel_test|agent_settings_test|service_ipc_test|installer_test|uninstaller_test"'

# 2. 桥接层与 ROI 局部放大闭环测试
third_party\miniskydive\.venv\Scripts\python.exe tests\test_host_bridge.py

# 3. 确认子模块无脏改动
git -C third_party/miniskydive status --short
```
